/*
 * wifi_transfer.c - v1.7 "WiFi 传书" screen: QR code + non-blocking HTTP server.
 *
 * Behaviour (contract: include/wifi_transfer.h, plan docs/V17-PLAN.md §3.3):
 *   - port 8080, up to WIFI_MAX_CLIENTS simultaneous TCP connections, all
 *     socket I/O non-blocking with a per-frame budget so the UI never freezes;
 *   - GET  /            -> embedded mobile HTML page (UTF-8) listing the books
 *                          found on the SD card + a JS upload area;
 *   - PUT  /upload?to=books|music&name=... -> raw body streamed to disk
 *                          (books -> sdmc:/books/传书/, music -> sdmc:/music/,
 *                          <= 200 MB, 16 KB chunks, sanitized file name,
 *                          ".part" file renamed only after a complete upload);
 *   - GET  /download?p= -> allowed only inside the book roots; streams the file
 *                          with Content-Type/Content-Length + Connection: close;
 *   - GET  /status      -> plain text "ready files=N recv=M ip=x.x.x.x";
 *   - GET  /favicon.ico -> 204 No Content (phone browsers probe it).
 *
 * v1.7.1 (real-device fix):
 *   - multiple connections: phone browsers open preconnect/speculative sockets;
 *     a single-client state machine stalled on the first idle socket and the
 *     real page request never got served (white screen on the phone).  Now up
 *     to 4 slots are accepted per frame, idle ones are evicted if needed and
 *     every slot has independent header/response/upload state;
 *   - SOC session is initialized once and kept until wifiTransferExit() (i.e.
 *     appExit).  Leaving the WiFi screen only closes the listen socket and
 *     clients, which avoids repeated SOC init/exit churn on real hardware;
 *   - diagnostic log lines (one per event/request, short):
 *       wifi: conn open  <ip:port> slot=N
 *       wifi: req <METHOD> <path> hdr=<n> slot=N
 *       wifi: resp <code> bytes=<n> slot=N
 *       wifi: conn close slot=N reason=...
 *       wifi: recv err slot=N errno=<n>
 *     plus the existing qr selftest / server ready / upload / recv / leave
 *     lines.
 *
 * socInit() failure (emulator / no Wi-Fi) is handled gracefully: the screen
 * shows a readable error and B still returns to the shelf.
 *
 * All working memory is static: no per-frame or per-request malloc.
 */
#include "wifi_transfer.h"

#include <3ds.h>
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "app.h"        /* appLog(), appNowMs(), formatBytes() */
#include "qr.h"
#include "render.h"
#include "textdraw.h"
#include "theme.h"

/* ------------------------------------------------------------------------- */
/* constants                                                                 */
/* ------------------------------------------------------------------------- */

#define WIFI_PORT            8080
#define WIFI_SOC_BUF_SIZE    0x100000u      /* 1 MiB linear heap for socInit   */

#define WIFI_MAX_CLIENTS     4              /* concurrent TCP connections      */
#define WIFI_MAX_ACCEPTS     8              /* accept() calls per frame        */
#define WIFI_RX_SIZE         8192           /* per-client request buffer       */
#define WIFI_MAX_HEADER      4096
#define WIFI_IO_CHUNK        (16 * 1024)    /* per-client upload/download buf  */
#define WIFI_HTML_SIZE       (96 * 1024)    /* shared index page body cache    */
#define WIFI_HTML_CACHE_MS   3000           /* reuse page body for 3 s         */
#define WIFI_SEND_BUDGET     (96 * 1024)    /* bytes/frame per client (tx)     */
#define WIFI_RECV_BUDGET     (112 * 1024)   /* bytes/frame per client (upload) */

#define WIFI_IDLE_TIMEOUT_MS   5000         /* idle / half-open request        */
#define WIFI_UPLOAD_TIMEOUT_MS 20000        /* no body progress                */
#define WIFI_TX_TIMEOUT_MS     30000        /* stalled response                */

#define WIFI_MAX_UPLOAD      (200ull * 1024ull * 1024ull)
#define WIFI_MAX_NAME        200
#define WIFI_RECV_LIST       50
#define WIFI_MAX_BOOKS       200
#define WIFI_RESP_HEAD       1024
#define WIFI_HTML_TAIL_RESERVE 3000

#define WIFI_BOOK_DIR        "sdmc:/books/传书"
#define WIFI_MUSIC_DIR       "sdmc:/music"

/* v1.6 theme values shared with the rest of the app (no new palette) */
#define WIFI_HINT_BG         TH_RGBA(58, 52, 72, 235)
#define WIFI_QR_DARK         TH_RGBA(24, 22, 30, 255)

/* bottom-screen return button geometry (logical 320x240, rotation 0) */
#define WIFI_BTN_W           62.0f
#define WIFI_BTN_H           20.0f

/* ------------------------------------------------------------------------- */
/* types                                                                     */
/* ------------------------------------------------------------------------- */

typedef enum {
    WS_OFF = 0,
    WS_CONNECTING,
    WS_READY,
    WS_ERROR
} WifiState;

typedef struct {
    char name[WIFI_MAX_NAME + 8];
    u64  size;
    u8   toMusic;
} WifiRecv;

enum {
    CS_FREE = 0,        /* slot unused                                     */
    CS_HEADER,          /* reading/parsing the request header              */
    CS_UPLOAD,          /* receiving a PUT body into a .part file          */
    CS_TX               /* sending the response                            */
};

enum {
    TX_HEAD = 0,
    TX_BODY,
    TX_FILE,
    TX_DONE
};

/* One concurrent client.  Every slot owns its buffers so preconnect sockets,
 * the page request and an upload transfer cannot step on each other. */
typedef struct {
    int   fd;                       /* -1 = slot free                        */
    int   slot;
    int   state;
    u64   openedMs;
    u64   lastIoMs;

    char  peerIp[24];
    u16   peerPort;

    unsigned char rx[WIFI_RX_SIZE];
    int   rxLen;
    char  method[8];

    /* response */
    int   txStage;
    char  txHead[WIFI_RESP_HEAD];
    int   txHeadLen, txHeadOff;
    const unsigned char *txBody;
    int   txBodyLen, txBodyOff;
    bool  txUseHtml;                /* holds one s_htmlUsers reference       */
    int   respCode;
    u64   respBytes;
    char  respBody[1024];

    /* file streaming (GET /download) */
    int   txHasFile;
    FILE *file;
    u64   fileRemain;
    int   fileBufLen, fileBufOff;

    /* upload (PUT /upload) */
    int   upToMusic;
    u64   upTotal, upWritten, upRemain;
    char  upName[WIFI_MAX_NAME + 8];
    char  upFinal[320];
    char  upPart[328];

    /* scratch I/O buffer: upload chunks first, then download chunks (the two
     * states are mutually exclusive for one connection) */
    unsigned char io[WIFI_IO_CHUNK];
} WifiClient;

typedef struct {
    char *buf;
    int   len;
    int   cap;
} StrBuf;

typedef struct {
    bool hasContentLength;
    u64  contentLength;
    bool chunked;
} ReqHeaders;

/* ------------------------------------------------------------------------- */
/* state                                                                     */
/* ------------------------------------------------------------------------- */

static WifiState s_state = WS_OFF;
static bool       s_wantsExit;
static u32       *s_socMem;              /* kept until wifiTransferExit()      */
static bool       s_socReady;            /* socInit() succeeded                */
static int        s_listen = -1;
static char       s_ip[24];
static char       s_url[64];
static char       s_error[192];
static char       s_connMsg[96];
static u64        s_lastIpTryMs;
static int        s_receivedTotal;       /* files received in this session     */
static WifiRecv   s_recvList[WIFI_RECV_LIST];
static int        s_recvHead;
static int        s_recvStored;
static int        s_scroll;
static u64        s_lastScrollMs;
static u64        s_lastAcceptErrMs;

/* v1.7.1 on-screen diagnostics (also used by /status): one short line about
 * the most recent request/response, plus a failure reason when something
 * inside the request pipeline failed. */
static int  s_reqCount;
static char s_lastReqMethod[8];
static char s_lastReqPath[48];
static int  s_lastRespCode;
static u64  s_lastRespBytes;
static char s_lastFail[40];
static u64  s_lastFailMs;

static WifiClient s_clients[WIFI_MAX_CLIENTS];
static QrCode     s_qr;

/* shared index-page body cache: one builder, many concurrent readers */
static char s_html[WIFI_HTML_SIZE];
static int  s_htmlLen;
static int  s_htmlUsers;
static u64  s_htmlBuiltMs;

/* scratch buffers (used synchronously inside a request, single main thread) */
static char s_dlPath[420];
static char s_dispHeader[1200];
static char s_urlEncoded[1400];

/* book scan state */
static int     s_scanCount;
static StrBuf *s_scanSb;

/* ------------------------------------------------------------------------- */
/* forward declarations                                                      */
/* ------------------------------------------------------------------------- */

static void  clientFree(WifiClient *cl, const char *reason);
static void  sendSmallResponse(WifiClient *cl, int code, const char *ctype,
                               const char *body);
static void  startResponse(WifiClient *cl, int code, const char *ctype,
                           const unsigned char *body, int bodyLen,
                           bool useHtml);
static void  startResponseFile(WifiClient *cl, int code, const char *ctype,
                               FILE *f, u64 fileLen, const char *extraHeader);
static void  sendNoContent(WifiClient *cl);
static void  txPump(WifiClient *cl, u64 now, int budget);
static void  finishUpload(WifiClient *cl);
static int   queryParam(const char *query, const char *key, char *out, int cap);
static bool  pathAllowedForDownload(const char *path);
static void  setError(const char *msg);
static void  noteFail(const char *what);
static void  noteResponse(int code, u64 bytes);
static bool  openListen(void);
static void  closeListen(void);
static void  tryIpAndReady(void);
static void  netPoll(u64 now);
static int   buildResponseHead(char *buf, size_t cap, int code,
                               const char *ctype, u64 contentLength,
                               const char *extraHeader, bool headOnly);

/* ------------------------------------------------------------------------- */
/* small helpers                                                             */
/* ------------------------------------------------------------------------- */

static bool strEqI(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static bool headerNameIs(const char *name, int nameLen, const char *expect)
{
    int elen = (int)strlen(expect);
    if (nameLen != elen) return false;
    for (int i = 0; i < elen; i++) {
        if (tolower((unsigned char)name[i]) !=
            tolower((unsigned char)expect[i])) return false;
    }
    return true;
}

static void ipToString(u32 ip, char *out, size_t cap)
{
    const unsigned char *b = (const unsigned char *)&ip;
    snprintf(out, cap, "%u.%u.%u.%u", (unsigned)b[0], (unsigned)b[1],
             (unsigned)b[2], (unsigned)b[3]);
}

static int hexVal(int ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

/* Decode %XX and '+' inside a query value.  Returns length, -1 on overflow,
 * -2 when a NUL byte would be produced (rejected: path/name safety). */
static int urlDecodeBytes(const char *in, int inLen, char *out, int cap)
{
    int o = 0;
    for (int i = 0; i < inLen;) {
        int c = (unsigned char)in[i];
        if (c == '%' && i + 2 < inLen) {
            int hi = hexVal((unsigned char)in[i + 1]);
            int lo = hexVal((unsigned char)in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                c = (hi << 4) | lo;
                i += 3;
            } else {
                i++;
            }
        } else if (c == '+') {
            c = ' ';
            i++;
        } else {
            i++;
        }
        if (c == 0) return -2;
        if (o >= cap - 1) return -1;
        out[o++] = (char)c;
    }
    out[o] = 0;
    return o;
}

/* First value of ?key=... in a query string, percent-decoded.
 * Returns decoded length, -1 when absent/too long, -2 when it contains NUL. */
static int queryParam(const char *query, const char *key, char *out, int cap)
{
    if (!query || !key) return -1;
    size_t klen = strlen(key);
    const char *p = query;
    while (*p) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        if (eq && (size_t)(eq - p) == klen && memcmp(p, key, klen) == 0) {
            return urlDecodeBytes(eq + 1, (int)(end - eq - 1), out, cap);
        }
        if (!amp) break;
        p = amp + 1;
    }
    return -1;
}

static int urlEncodeBytes(const char *in, int inLen, char *out, int cap)
{
    static const char hex[] = "0123456789ABCDEF";
    int o = 0;
    for (int i = 0; i < inLen; i++) {
        unsigned char c = (unsigned char)in[i];
        bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                    c == '.' || c == '~' || c == '/' || c == '@';
        if (safe) {
            if (o + 1 >= cap) return -1;
            out[o++] = (char)c;
        } else {
            if (o + 3 >= cap) return -1;
            out[o++] = '%';
            out[o++] = hex[(c >> 4) & 0xF];
            out[o++] = hex[c & 0xF];
        }
    }
    out[o] = 0;
    return o;
}

/* Truncate UTF-8 text to at most cap bytes without cutting a sequence. */
static int utf8Truncate(char *buf, int len, int cap)
{
    if (len > cap) len = cap;
    while (len > 0) {
        int i = len - 1;
        while (i > 0 && (((unsigned char)buf[i]) & 0xC0) == 0x80) i--;
        unsigned char lead = (unsigned char)buf[i];
        int need;
        if (lead < 0x80) need = 1;
        else if ((lead & 0xE0) == 0xC0) need = 2;
        else if ((lead & 0xF0) == 0xE0) need = 3;
        else if ((lead & 0xF8) == 0xF0) need = 4;
        else need = 1;
        if (len - i >= need) break;
        len = i;
    }
    buf[len] = 0;
    return len;
}

/* Base name + FAT-hostile character filtering, same rules as the Python test. */
static int sanitizeFilename(const char *in, int inLen, char *out, int cap)
{
    int start = 0;
    for (int i = 0; i < inLen; i++) {
        if (in[i] == '/' || in[i] == '\\') start = i + 1;
    }
    int o = 0;
    for (int i = start; i < inLen; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|' || c < 0x20 ||
            c == 0x7F) {
            c = '_';
        }
        if (o >= cap - 1) return -1;
        out[o++] = (char)c;
    }
    out[o] = 0;
    /* strip leading blanks/dots ('.', '..', hidden names) and trailing blanks */
    int begin = 0;
    for (;;) {
        while (out[begin] == ' ' || out[begin] == '\t') begin++;
        if (out[begin] == '.') {
            begin++;
            continue;
        }
        break;
    }
    int end = o;
    while (end > begin && (out[end - 1] == ' ' || out[end - 1] == '\t')) end--;
    if (end <= begin) return -1;
    int len = end - begin;
    memmove(out, out + begin, (size_t)len);
    out[len] = 0;
    len = utf8Truncate(out, len, WIFI_MAX_NAME);
    if (len <= 0) return -1;
    return len;
}

/* ------------------------------------------------------------------------- */
/* string builder / HTML escaping                                            */
/* ------------------------------------------------------------------------- */

static void sbAdd(StrBuf *sb, const char *s)
{
    if (!sb || !s || sb->len >= sb->cap) return;
    int n = (int)strlen(s);
    if (sb->len + n >= sb->cap) n = sb->cap - 1 - sb->len;
    if (n > 0) {
        memcpy(sb->buf + sb->len, s, (size_t)n);
        sb->len += n;
    }
    sb->buf[sb->len] = 0;
}

static void sbAddFmt(StrBuf *sb, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    sbAdd(sb, tmp);
}

static void sbAddHtml(StrBuf *sb, const char *s)
{
    while (s && *s) {
        switch (*s) {
        case '&': sbAdd(sb, "&amp;"); break;
        case '<': sbAdd(sb, "&lt;"); break;
        case '>': sbAdd(sb, "&gt;"); break;
        case '"': sbAdd(sb, "&quot;"); break;
        case '\'': sbAdd(sb, "&#39;"); break;
        default: {
            char one[2] = { *s, 0 };
            sbAdd(sb, one);
            break;
        }
        }
        s++;
    }
}

/* ------------------------------------------------------------------------- */
/* SD card book scan (shelf download list)                                   */
/* ------------------------------------------------------------------------- */

static const char *const s_bookRoots[] = {
    "sdmc:/books",
    "sdmc:/novels",
    "sdmc:/小说",
    "sdmc:/3ds/Reader/books"
};
#define WIFI_BOOK_ROOT_COUNT 4

static bool extIsBook(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strEqI(dot, ".epub") || strEqI(dot, ".txt") ||
           strEqI(dot, ".cbz") || strEqI(dot, ".zip");
}

/* v1.8: audio files are routed by extension, not by the page's target
   selector.  An .mp3 upload always lands in sdmc:/music (the player's scan
   root) even when the user left "电子书 → /books/传书/" selected, so a phone
   import can never end up in a directory the reader does not scan. */
static bool extIsAudio(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strEqI(dot, ".mp3");
}

static bool appendBookItem(StrBuf *sb, const char *name, u64 size,
                           const char *path)
{
    if (!sb) return true;
    /* reserve room for the page tail so the HTML stays well formed */
    int pathLen = (int)strlen(path);
    int nameLen = (int)strlen(name);
    int need = pathLen * 3 + nameLen * 6 + 160;
    if (sb->len + need + WIFI_HTML_TAIL_RESERVE > sb->cap) return false;

    char sizeStr[32];
    formatBytes(size, sizeStr, sizeof(sizeStr));
    int enc = urlEncodeBytes(path, pathLen, s_urlEncoded, (int)sizeof(s_urlEncoded));
    if (enc < 0) return true;   /* skip this entry, keep the page valid */

    sbAdd(sb, "<li><a href=\"/download?p=");
    sbAdd(sb, s_urlEncoded);
    sbAdd(sb, "\"><span class=\"n\">");
    sbAddHtml(sb, name);
    sbAdd(sb, "</span><span class=\"s\">");
    sbAdd(sb, sizeStr);
    sbAdd(sb, "</span></a></li>\n");
    return true;
}

static void scanDirBooks(const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    char path[512];
    while ((e = readdir(d)) != NULL) {
        if (s_scanCount >= WIFI_MAX_BOOKS) break;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        int n = snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (n <= 0 || n >= (int)sizeof(path)) continue;
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 1) scanDirBooks(path, depth + 1);
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        if (!extIsBook(e->d_name)) continue;
        s_scanCount++;
        if (s_scanSb && !appendBookItem(s_scanSb, e->d_name, (u64)st.st_size, path)) {
            break;
        }
    }
    closedir(d);
}

/* Walk the allowed book roots.  sb == NULL -> only count.  Returns count. */
static int scanBooks(StrBuf *sb)
{
    s_scanCount = 0;
    s_scanSb = sb;
    for (int i = 0; i < WIFI_BOOK_ROOT_COUNT; i++) scanDirBooks(s_bookRoots[i], 0);
    s_scanSb = NULL;
    return s_scanCount;
}

/* ------------------------------------------------------------------------- */
/* embedded mobile HTML page                                                 */
/* ------------------------------------------------------------------------- */

static const char *const s_htmlHead =
"<!DOCTYPE html>\n"
"<html lang=\"zh-CN\"><head>\n"
"<meta charset=\"utf-8\">\n"
"<meta name=\"viewport\" content=\"width=device-width,initial-scale=1,viewport-fit=cover\">\n"
"<meta name=\"theme-color\" content=\"#f8f4ec\">\n"
"<link rel=\"icon\" href=\"data:,\">\n"
"<title>轻书架 3DS · WiFi 传书</title>\n"
"<style>\n"
":root{--cream:#f8f4ec;--card:#fff;--ink:#3a3448;--dim:#746c84;--accent:#6074c4;--line:#e4ddd1}\n"
"*{box-sizing:border-box}\n"
"body{margin:0;background:var(--cream);color:var(--ink);font-family:-apple-system,BlinkMacSystemFont,'PingFang SC','Microsoft YaHei',sans-serif}\n"
"header{padding:18px 16px 4px}\n"
"h1{font-size:19px;margin:0;font-weight:600}\n"
".sub{color:var(--dim);font-size:13px;margin:5px 0 0}\n"
"main{padding:6px 12px 100px}\n"
".card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:14px;margin:12px 0;box-shadow:0 1px 2px rgba(90,80,70,.06)}\n"
"h2{font-size:15px;margin:0 0 10px;color:var(--accent);font-weight:600}\n"
"select,button{font-size:15px;padding:8px 10px;border-radius:10px;border:1px solid var(--line);background:#fff;color:var(--ink)}\n"
"input[type=file]{display:block;margin:12px 0 0;font-size:14px;width:100%}\n"
".note{color:var(--dim);font-size:12px;margin:10px 0 0;line-height:1.55}\n"
".up{display:flex;justify-content:space-between;gap:10px;font-size:13px;padding:7px 0;border-bottom:1px dashed var(--line)}\n"
".up b{font-weight:500;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}\n"
".up i{color:var(--accent);font-style:normal;white-space:nowrap}\n"
"ul.list{list-style:none;margin:0;padding:0}\n"
"ul.list li a{display:flex;justify-content:space-between;align-items:baseline;gap:10px;padding:10px 2px;border-bottom:1px solid #f0ebe2;color:var(--ink);text-decoration:none}\n"
"ul.list li a:active{background:#f5f2fb}\n"
".n{overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-size:14px}\n"
".s{color:var(--dim);font-size:12px;white-space:nowrap}\n"
".empty{color:var(--dim);font-size:13px;padding:10px 0}\n"
"footer{position:fixed;left:0;right:0;bottom:0;padding:10px 14px calc(10px + env(safe-area-inset-bottom));background:rgba(58,52,72,.95);color:#fff;font-size:12px;line-height:1.55}\n"
"</style></head><body>\n"
"<header><h1>轻书架 BookShelf 3DS</h1><p class=\"sub\">WiFi 传书 · 端口 8080 · 仅限同一局域网</p></header>\n"
"<main>\n"
"<section class=\"card\">\n"
"<h2>上传到 3DS</h2>\n"
"<label>保存到：<select id=\"to\"><option value=\"books\">电子书 → /books/传书/</option><option value=\"music\">音乐 / MP3 → /music/</option></select></label>\n"
"<p class=\"note\">MP3 文件会按扩展名自动保存到 /music/（与上面的选择无关），阅读器的 MP3 播放器只扫描音乐目录。</p>\n"
"<p class=\"note\">在下方选择文件（可多选），会逐个上传并显示进度。</p>\n"
"<input id=\"f\" type=\"file\" multiple>\n"
"<div id=\"log\"></div>\n"
"<p class=\"note\">单文件上限 200 MB；上传完成后页面会自动刷新下载列表。</p>\n"
"</section>\n"
"<section class=\"card\">\n"
"<h2>从 3DS 下载</h2>\n"
"<ul class=\"list\" id=\"list\">\n";

static const char *const s_htmlFoot =
"</section>\n"
"</main>\n"
"<footer>电子书 → /books/传书/ · MP3 自动 → /music/ · 本服务只在局域网内可用，3DS 未做登录鉴权，请不要在公共 WiFi 使用</footer>\n"
"<script>\n"
"var sel=document.getElementById('to'),inp=document.getElementById('f'),log=document.getElementById('log');\n"
"function up(file){\n"
"  return new Promise(function(resolve,reject){\n"
"    var isMp3=/\\.mp3$/i.test(file.name);\n"
"    var to=isMp3?'music':sel.value;\n"
"    var row=document.createElement('div');row.className='up';\n"
"    var name=document.createElement('b');name.textContent=file.name;\n"
"    var st=document.createElement('i');st.textContent=isMp3?'等待 → /music':'等待';\n"
"    row.appendChild(name);row.appendChild(st);log.appendChild(row);\n"
"    var xhr=new XMLHttpRequest();\n"
"    xhr.open('PUT','/upload?to='+encodeURIComponent(to)+'&name='+encodeURIComponent(file.name));\n"
"    xhr.upload.onprogress=function(e){if(e.lengthComputable){st.textContent=Math.round(e.loaded*100/e.total)+'%'+(isMp3?' → /music':'');}};\n"
"    xhr.onload=function(){if(xhr.status===200){st.textContent=isMp3?'已保存 /music':'已保存';resolve();}else{st.textContent='失败 '+xhr.status;reject(new Error('http'));}};\n"
"    xhr.onerror=function(){st.textContent='网络错误';reject(new Error('net'));};\n"
"    xhr.send(file);\n"
"  });\n"
"}\n"
"inp.addEventListener('change',function(){\n"
"  var files=Array.prototype.slice.call(inp.files);if(!files.length)return;\n"
"  var chain=Promise.resolve();\n"
"  files.forEach(function(f){chain=chain.then(function(){return up(f);}).catch(function(){});});\n"
"  chain.then(function(){setTimeout(function(){location.href='/';},800);});\n"
"});\n"
"</script>\n"
"</body></html>\n";

static int buildIndexPage(void)
{
    StrBuf sb;
    sb.buf = s_html;
    sb.len = 0;
    sb.cap = (int)sizeof(s_html);
    s_html[0] = 0;

    sbAdd(&sb, s_htmlHead);
    int files = scanBooks(&sb);
    if (files == 0) {
        sbAdd(&sb, "<li class=\"empty\">SD 卡上还没有书籍，先上传一本吧。</li>\n");
    }
    sbAdd(&sb, "</ul>\n<p class=\"note\">");
    sbAddFmt(&sb, "共 %d 个可下载文件", files);
    sbAdd(&sb, " · 目录：/books、/novels、/小说、/3ds/Reader/books</p>\n");
    sbAdd(&sb, s_htmlFoot);
    return sb.len;
}

/* Grab a reference to the shared page body.  The page is rebuilt only when no
 * client is still streaming it (or the cache is stale and no reader holds it),
 * so several browser connections can fetch the same page in parallel. */
static const unsigned char *acquireIndexBody(int *outLen)
{
    const u64 now = appNowMs();
    if (s_htmlUsers == 0 &&
        (s_htmlLen == 0 || now - s_htmlBuiltMs > WIFI_HTML_CACHE_MS)) {
        s_htmlLen = buildIndexPage();
        s_htmlBuiltMs = now;
        appLog("wifi: index built bytes=%d books=%d", s_htmlLen, s_scanCount);
    }
    s_htmlUsers++;
    *outLen = s_htmlLen;
    return (const unsigned char *)s_html;
}

static void releaseIndexBody(void)
{
    if (s_htmlUsers > 0) s_htmlUsers--;
}

/* ------------------------------------------------------------------------- */
/* HTTP request parsing                                                      */
/* ------------------------------------------------------------------------- */

static int findHeaderEnd(const unsigned char *buf, int len)
{
    for (int i = 0; i + 3 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' &&
            buf[i + 2] == '\r' && buf[i + 3] == '\n') return i + 4;
    }
    return -1;
}

/* Parse "METHOD SP TARGET SP HTTP/1.x".  Returns the header start offset.
 * Both HTTP/1.0 and HTTP/1.1 requests are accepted (we always answer with
 * Connection: close, so keep-alive clients simply reconnect). */
static bool parseRequestLine(const unsigned char *buf, int bufLen,
                             char *method, int mcap, char *target, int tcap,
                             int *headerStart)
{
    int lineEnd = -1;
    for (int i = 0; i + 1 < bufLen; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n') {
            lineEnd = i;
            break;
        }
    }
    if (lineEnd <= 0 || lineEnd >= 900) return false;
    char line[904];
    memcpy(line, buf, (size_t)lineEnd);
    line[lineEnd] = 0;
    char *sp1 = strchr(line, ' ');
    if (!sp1) return false;
    *sp1 = 0;
    char *sp2 = strchr(sp1 + 1, ' ');
    if (!sp2) return false;
    *sp2 = 0;
    const char *proto = sp2 + 1;
    if (strcmp(proto, "HTTP/1.1") != 0 && strcmp(proto, "HTTP/1.0") != 0) {
        return false;
    }
    int mlen = (int)strlen(line);
    int tlen = (int)strlen(sp1 + 1);
    if (mlen <= 0 || tlen <= 0) return false;
    if (mlen >= mcap || tlen >= tcap) return false;
    memcpy(method, line, (size_t)mlen + 1);
    memcpy(target, sp1 + 1, (size_t)tlen + 1);
    *headerStart = lineEnd + 2;
    return true;
}

/* Rewrite absolute-form targets ("GET http://host/path HTTP/1.1") to origin
 * form; some clients/proxies send that.  Returns a pointer inside target. */
static char *originFormTarget(char *target)
{
    if (strncmp(target, "http://", 7) == 0) {
        char *slash = strchr(target + 7, '/');
        return slash ? slash : (target + strlen(target));
    }
    if (strncmp(target, "https://", 8) == 0) {
        char *slash = strchr(target + 8, '/');
        return slash ? slash : (target + strlen(target));
    }
    return target;
}

static void parseHeaders(const unsigned char *buf, int start, int end,
                         ReqHeaders *h)
{
    memset(h, 0, sizeof(*h));
    int p = start;
    while (p < end) {
        int lineEnd = p;
        while (lineEnd + 1 < end &&
               !(buf[lineEnd] == '\r' && buf[lineEnd + 1] == '\n')) lineEnd++;
        int n = lineEnd - p;
        if (n <= 0) break;
        int colon = -1;
        for (int i = 0; i < n; i++) {
            if (buf[p + i] == ':') {
                colon = i;
                break;
            }
        }
        if (colon > 0) {
            const char *name = (const char *)buf + p;
            int nameLen = colon;
            while (nameLen > 0 &&
                   (name[nameLen - 1] == ' ' || name[nameLen - 1] == '\t')) {
                nameLen--;
            }
            const char *value = (const char *)buf + p + colon + 1;
            int valueLen = n - colon - 1;
            if (headerNameIs(name, nameLen, "content-length")) {
                int b = 0;
                while (b < valueLen &&
                       (value[b] == ' ' || value[b] == '\t')) b++;
                int e = valueLen;
                while (e > b &&
                       (value[e - 1] == ' ' || value[e - 1] == '\t')) e--;
                u64 v = 0;
                bool ok = (e > b);
                for (int i = b; i < e && ok; i++) {
                    char ch = value[i];
                    if (ch < '0' || ch > '9') {
                        ok = false;
                        break;
                    }
                    v = v * 10 + (u64)(ch - '0');
                    if (v > 0xFFFFFFFFFFFFull) ok = false;
                }
                if (ok) {
                    h->hasContentLength = true;
                    h->contentLength = v;
                }
            } else if (headerNameIs(name, nameLen, "transfer-encoding")) {
                for (int i = 0; i + 7 <= valueLen; i++) {
                    if (headerNameIs(value + i, 7, "chunked")) {
                        h->chunked = true;
                        break;
                    }
                }
            }
        }
        p = lineEnd + 2;
    }
}

/* ------------------------------------------------------------------------- */
/* HTTP response building / logging                                          */
/* ------------------------------------------------------------------------- */

static const char *httpReason(int code)
{
    switch (code) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 414: return "URI Too Long";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default:  return "Error";
    }
}

static int buildResponseHead(char *buf, size_t cap, int code,
                             const char *ctype, u64 contentLength,
                             const char *extraHeader, bool headOnly)
{
    const char *reason = httpReason(code);
    int n;
    if (extraHeader && extraHeader[0]) {
        n = snprintf(buf, cap,
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %llu\r\n"
                     "%s\r\n"
                     "Connection: close\r\n"
                     "Cache-Control: no-store\r\n"
                     "\r\n",
                     code, reason, ctype ? ctype : "application/octet-stream",
                     (unsigned long long)contentLength, extraHeader);
    } else if (code == 204) {
        /* 204 must not carry a body; omit Content-Type/Content-Length too */
        n = snprintf(buf, cap,
                     "HTTP/1.1 204 No Content\r\n"
                     "Connection: close\r\n"
                     "Cache-Control: no-store\r\n"
                     "\r\n");
    } else {
        (void)headOnly;
        n = snprintf(buf, cap,
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %llu\r\n"
                     "Connection: close\r\n"
                     "Cache-Control: no-store\r\n"
                     "\r\n",
                     code, reason, ctype ? ctype : "application/octet-stream",
                     (unsigned long long)contentLength);
    }
    if (n < 0) return 0;
    if ((size_t)n >= cap) return (int)cap - 1;
    return n;
}

static void startResponseCommon(WifiClient *cl, int code,
                                const unsigned char *body, int bodyLen,
                                bool useHtml)
{
    cl->txHeadLen = buildResponseHead(cl->txHead, sizeof(cl->txHead), code,
                                      NULL, (u64)bodyLen, NULL, false);
    cl->txHeadOff = 0;
    cl->txBody = body;
    cl->txBodyLen = bodyLen;
    cl->txBodyOff = 0;
    cl->txHasFile = 0;
    cl->file = NULL;
    cl->fileRemain = 0;
    cl->fileBufLen = 0;
    cl->fileBufOff = 0;
    cl->txUseHtml = useHtml;
    cl->respCode = code;
    cl->respBytes = (u64)bodyLen;
    cl->txStage = TX_HEAD;
    cl->state = CS_TX;
    cl->lastIoMs = appNowMs();
}

/* Small responses: body is copied into the per-client buffer. */
static void startResponse(WifiClient *cl, int code, const char *ctype,
                          const unsigned char *body, int bodyLen,
                          bool useHtml)
{
    int copy = bodyLen;
    if (copy < 0) copy = 0;
    if (copy > (int)sizeof(cl->respBody) - 1) copy = (int)sizeof(cl->respBody) - 1;
    if (body && copy > 0) memcpy(cl->respBody, body, (size_t)copy);
    cl->respBody[copy] = 0;
    startResponseCommon(cl, code, (const unsigned char *)cl->respBody, copy,
                        useHtml);
    /* rebuild the head with the proper content type */
    cl->txHeadLen = buildResponseHead(cl->txHead, sizeof(cl->txHead), code,
                                      ctype, (u64)copy, NULL, false);
    appLog("wifi: resp %d bytes=%d slot=%d", code, copy, cl->slot);
    noteResponse(code, (u64)copy);
}

static void sendSmallResponse(WifiClient *cl, int code, const char *ctype,
                              const char *body)
{
    startResponse(cl, code, ctype, (const unsigned char *)(body ? body : ""),
                  body ? (int)strlen(body) : 0, false);
}

/* Index page: body lives in the shared s_html cache (already acquired). */
static void sendIndexResponse(WifiClient *cl, int bodyLen)
{
    startResponseCommon(cl, 200, (const unsigned char *)s_html, bodyLen, true);
    cl->txHeadLen = buildResponseHead(cl->txHead, sizeof(cl->txHead), 200,
                                      "text/html; charset=utf-8",
                                      (u64)bodyLen, NULL, false);
    appLog("wifi: resp 200 bytes=%d slot=%d ctype=html", bodyLen, cl->slot);
    noteResponse(200, (u64)bodyLen);
}

static void sendNoContent(WifiClient *cl)
{
    cl->txHeadLen = buildResponseHead(cl->txHead, sizeof(cl->txHead), 204,
                                      NULL, 0, NULL, true);
    cl->txHeadOff = 0;
    cl->txBody = NULL;
    cl->txBodyLen = 0;
    cl->txBodyOff = 0;
    cl->txHasFile = 0;
    cl->txUseHtml = false;
    cl->file = NULL;
    cl->respCode = 204;
    cl->respBytes = 0;
    cl->txStage = TX_HEAD;
    cl->state = CS_TX;
    cl->lastIoMs = appNowMs();
    appLog("wifi: resp 204 bytes=0 slot=%d", cl->slot);
    noteResponse(204, 0);
}

static void startResponseFile(WifiClient *cl, int code, const char *ctype,
                              FILE *f, u64 fileLen, const char *extraHeader)
{
    cl->txHeadLen = buildResponseHead(cl->txHead, sizeof(cl->txHead), code,
                                      ctype, fileLen, extraHeader, false);
    cl->txHeadOff = 0;
    cl->txBody = NULL;
    cl->txBodyLen = 0;
    cl->txBodyOff = 0;
    cl->txHasFile = 1;
    cl->txUseHtml = false;
    cl->file = f;
    cl->fileRemain = fileLen;
    cl->fileBufLen = 0;
    cl->fileBufOff = 0;
    cl->respCode = code;
    cl->respBytes = fileLen;
    cl->txStage = TX_HEAD;
    cl->state = CS_TX;
    cl->lastIoMs = appNowMs();
    appLog("wifi: resp %d bytes=%llu slot=%d ctype=file", code,
           (unsigned long long)fileLen, cl->slot);
    noteResponse(code, fileLen);
}

/* ------------------------------------------------------------------------- */
/* request handlers                                                          */
/* ------------------------------------------------------------------------- */

static void noteFail(const char *what)
{
    snprintf(s_lastFail, sizeof(s_lastFail), "%s", what ? what : "?");
    s_lastFailMs = appNowMs();
}

static void noteResponse(int code, u64 bytes)
{
    s_lastRespCode = code;
    s_lastRespBytes = bytes;
}

static void handleIndex(WifiClient *cl)
{
    int len = 0;
    acquireIndexBody(&len);
    cl->txUseHtml = true;              /* releaseIndexBody() runs on close */
    sendIndexResponse(cl, len);
}

static void handleStatus(WifiClient *cl)
{
    char body[224];
    int files = scanBooks(NULL);
    const char *ip = s_ip[0] ? s_ip : "0.0.0.0";
    snprintf(body, sizeof(body), "%s files=%d recv=%d req=%d ip=%s",
             wifiTransferStatusToken(), files, s_receivedTotal, s_reqCount, ip);
    sendSmallResponse(cl, 200, "text/plain; charset=utf-8", body);
}

static const char *contentTypeForPath(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (strEqI(dot, ".epub")) return "application/epub+zip";
    if (strEqI(dot, ".txt")) return "text/plain; charset=utf-8";
    if (strEqI(dot, ".cbz") || strEqI(dot, ".zip")) return "application/zip";
    return "application/octet-stream";
}

static bool pathAllowedForDownload(const char *path)
{
    size_t len = strlen(path);
    if (len < 7 || len > 400) return false;
    if (strncmp(path, "sdmc:/", 6) != 0) return false;
    if (strchr(path, '\\') != NULL) return false;
    {
        const char *seg = path;
        while (*seg) {
            const char *slash = strchr(seg, '/');
            size_t n = slash ? (size_t)(slash - seg) : strlen(seg);
            if (n == 2 && seg[0] == '.' && seg[1] == '.') return false;
            if (!slash) break;
            seg = slash + 1;
        }
    }
    for (int i = 0; i < WIFI_BOOK_ROOT_COUNT; i++) {
        size_t rl = strlen(s_bookRoots[i]);
        if (strncmp(path, s_bookRoots[i], rl) != 0) continue;
        if (path[rl] != '/') continue;
        if (path[rl + 1] == 0) continue;
        return true;
    }
    return false;
}

static void buildContentDisposition(const char *path, char *out, size_t cap)
{
    const char *base = path;
    const char *slash = strrchr(path, '/');
    if (slash) base = slash + 1;
    char fallback[WIFI_MAX_NAME + 8];
    int fl = 0;
    for (const char *p = base; *p && fl < (int)sizeof(fallback) - 1; p++) {
        unsigned char c = (unsigned char)*p;
        fallback[fl++] = (c < 0x20 || c >= 0x7F || c == '"' || c == '\\')
                             ? '_' : (char)c;
    }
    fallback[fl] = 0;
    char enc[WIFI_MAX_NAME * 8 + 1];
    int en = urlEncodeBytes(base, (int)strlen(base), enc, (int)sizeof(enc));
    if (en < 0) enc[0] = 0;
    snprintf(out, cap,
             "Content-Disposition: attachment; filename=\"%s\"; "
             "filename*=UTF-8''%s",
             fallback, enc);
}

static void handleDownload(WifiClient *cl, const char *query)
{
    if (!query) {
        sendSmallResponse(cl, 400, "text/plain; charset=utf-8",
                          "missing path\n");
        return;
    }
    int n = queryParam(query, "p", s_dlPath, (int)sizeof(s_dlPath));
    if (n == -2) {
        sendSmallResponse(cl, 400, "text/plain; charset=utf-8", "bad path\n");
        return;
    }
    if (n < 0) {
        sendSmallResponse(cl, 414, "text/plain; charset=utf-8",
                          "path too long\n");
        return;
    }
    if (!pathAllowedForDownload(s_dlPath)) {
        appLog("wifi: 403 download path=%.60s", s_dlPath);
        sendSmallResponse(cl, 403, "text/plain; charset=utf-8", "forbidden\n");
        return;
    }
    struct stat st;
    if (stat(s_dlPath, &st) != 0 || !S_ISREG(st.st_mode)) {
        sendSmallResponse(cl, 404, "text/plain; charset=utf-8", "not found\n");
        return;
    }
    FILE *f = fopen(s_dlPath, "rb");
    if (!f) {
        noteFail("file open fail");
        sendSmallResponse(cl, 500, "text/plain; charset=utf-8",
                          "open failed\n");
        return;
    }
    u64 size = (u64)st.st_size;
    buildContentDisposition(s_dlPath, s_dispHeader, sizeof(s_dispHeader));
    appLog("wifi: download size=%llu path=%.100s",
           (unsigned long long)size, s_dlPath);
    startResponseFile(cl, 200, contentTypeForPath(s_dlPath), f, size,
                      s_dispHeader);
}

static bool closeUploadFile(FILE *f)
{
    bool ok = true;
    if (!f) return false;
    if (fflush(f) != 0) ok = false;
    (void)fsync(fileno(f));        /* best effort: some devoptabs lack fsync */
    if (fclose(f) != 0) ok = false;
    return ok;
}

static void finishUpload(WifiClient *cl)
{
    bool ok = true;
    if (cl->file) {
        if (!closeUploadFile(cl->file)) ok = false;
        cl->file = NULL;
    }
    if (!ok || cl->upWritten != cl->upTotal) {
        remove(cl->upPart);
        noteFail("upload fail");
        appLog("wifi: upload failed name=%s got=%llu/%llu",
               cl->upName, (unsigned long long)cl->upWritten,
               (unsigned long long)cl->upTotal);
        sendSmallResponse(cl, 500, "text/plain; charset=utf-8",
                          "write failed\n");
        return;
    }
    /* libctru FatFS rename() does not overwrite an existing destination, so
     * remove it first (same workaround as docWriteFileAtomic in doc.c). */
    remove(cl->upFinal);
    if (rename(cl->upPart, cl->upFinal) != 0) {
        remove(cl->upFinal);
        if (rename(cl->upPart, cl->upFinal) != 0) {
            remove(cl->upPart);
            noteFail("upload rename fail");
            appLog("wifi: rename failed name=%s", cl->upName);
            sendSmallResponse(cl, 500, "text/plain; charset=utf-8",
                              "rename failed\n");
            return;
        }
    }
    const char *toName = cl->upToMusic ? "music" : "books";
    int idx = s_recvHead;
    snprintf(s_recvList[idx].name, sizeof(s_recvList[idx].name), "%s",
             cl->upName);
    s_recvList[idx].size = cl->upWritten;
    s_recvList[idx].toMusic = (u8)(cl->upToMusic ? 1 : 0);
    s_recvHead = (s_recvHead + 1) % WIFI_RECV_LIST;
    if (s_recvStored < WIFI_RECV_LIST) s_recvStored++;
    s_scroll = 0;
    s_receivedTotal++;
    appLog("wifi: recv name=%s size=%llu to=%s",
           cl->upName, (unsigned long long)cl->upWritten, toName);
    sendSmallResponse(cl, 200, "text/plain; charset=utf-8", "ok\n");
}

static void handleUpload(WifiClient *cl, const char *query, int headEnd,
                         const ReqHeaders *h)
{
    char toRaw[24];
    int toLen = queryParam(query, "to", toRaw, (int)sizeof(toRaw));
    int toMusic = (toLen > 0 && strEqI(toRaw, "music")) ? 1 : 0;

    char rawName[WIFI_MAX_NAME * 4 + 8];
    int nameLen = queryParam(query, "name", rawName, (int)sizeof(rawName));
    if (nameLen <= 0) {
        sendSmallResponse(cl, 400, "text/plain; charset=utf-8",
                          "missing name\n");
        return;
    }
    if (sanitizeFilename(rawName, nameLen, cl->upName,
                         (int)sizeof(cl->upName)) <= 0) {
        sendSmallResponse(cl, 400, "text/plain; charset=utf-8", "bad name\n");
        return;
    }
    /* v1.8: audio is routed by extension: .mp3 always goes to /music, even
       when the page selector says "books" (the selector is only a hint). */
    const bool isAudio = extIsAudio(cl->upName);
    const bool audioRouted = isAudio && !toMusic;
    if (isAudio)
        toMusic = 1;
    if (!h->hasContentLength) {
        sendSmallResponse(cl, 411, "text/plain; charset=utf-8",
                          "Content-Length required\n");
        return;
    }
    if (h->chunked) {
        sendSmallResponse(cl, 411, "text/plain; charset=utf-8",
                          "chunked upload not supported\n");
        return;
    }
    if (h->contentLength > WIFI_MAX_UPLOAD) {
        sendSmallResponse(cl, 413, "text/plain; charset=utf-8",
                          "file larger than 200 MB\n");
        return;
    }
    const char *dir = toMusic ? WIFI_MUSIC_DIR : WIFI_BOOK_DIR;
    snprintf(cl->upFinal, sizeof(cl->upFinal), "%s/%s", dir, cl->upName);
    snprintf(cl->upPart, sizeof(cl->upPart), "%s.part", cl->upFinal);
    cl->upToMusic = toMusic;
    cl->upTotal = h->contentLength;
    cl->upWritten = 0;
    cl->upRemain = h->contentLength;
    remove(cl->upPart);
    cl->file = fopen(cl->upPart, "wb");
    if (!cl->file) {
        noteFail("upload open fail");
        appLog("wifi: upload open failed name=%s", cl->upName);
        sendSmallResponse(cl, 500, "text/plain; charset=utf-8",
                          "cannot create file\n");
        return;
    }
    cl->state = CS_UPLOAD;
    cl->lastIoMs = appNowMs();
    appLog("wifi: upload start name=%s to=%s size=%llu",
           cl->upName, toMusic ? "music" : "books",
           (unsigned long long)cl->upTotal);
    if (audioRouted)
        appLog("wifi: upload audio routed to music name=%s (page target=books)",
               cl->upName);

    /* bytes that arrived in the same packet as the request header */
    int left = cl->rxLen - headEnd;
    if (left > 0) {
        int take = left;
        if ((u64)take > cl->upRemain) take = (int)cl->upRemain;
        if (take > 0 &&
            fwrite(cl->rx + headEnd, 1, (size_t)take, cl->file) != (size_t)take) {
            fclose(cl->file);
            cl->file = NULL;
            remove(cl->upPart);
            noteFail("upload write fail");
            appLog("wifi: upload write failed name=%s", cl->upName);
            sendSmallResponse(cl, 500, "text/plain; charset=utf-8",
                              "write failed\n");
            return;
        }
        cl->upWritten += (u64)take;
        cl->upRemain -= (u64)take;
    }
    cl->rxLen = 0;
    if (cl->upRemain == 0) finishUpload(cl);
}

/* ------------------------------------------------------------------------- */
/* request dispatch                                                          */
/* ------------------------------------------------------------------------- */

static void dispatchRequest(WifiClient *cl, int headEnd)
{
    int headerStart = 0;
    char target[520];
    if (!parseRequestLine(cl->rx, headEnd, cl->method,
                          (int)sizeof(cl->method), target,
                          (int)sizeof(target), &headerStart)) {
        noteFail("req parse fail");
        s_lastReqMethod[0] = '?';
        s_lastReqMethod[1] = 0;
        s_lastReqPath[0] = 0;
        s_reqCount++;
        appLog("wifi: req bad slot=%d hdr=%d", cl->slot, headEnd);
        sendSmallResponse(cl, 400, "text/plain; charset=utf-8",
                          "bad request\n");
        return;
    }
    ReqHeaders h;
    parseHeaders(cl->rx, headerStart, headEnd, &h);

    char *path = originFormTarget(target);
    char *query = strchr(path, '?');
    if (query) {
        *query = 0;
        query++;
    }
    s_reqCount++;
    snprintf(s_lastReqMethod, sizeof(s_lastReqMethod), "%s", cl->method);
    snprintf(s_lastReqPath, sizeof(s_lastReqPath), "%s", path);
    appLog("wifi: req %s %.80s hdr=%d slot=%d", cl->method, path, headEnd,
           cl->slot);

    if (!strcmp(cl->method, "GET")) {
        if (!strcmp(path, "/")) {
            handleIndex(cl);
        } else if (!strcmp(path, "/status")) {
            handleStatus(cl);
        } else if (!strcmp(path, "/download")) {
            handleDownload(cl, query);
        } else if (!strcmp(path, "/favicon.ico")) {
            sendNoContent(cl);
        } else {
            sendSmallResponse(cl, 404, "text/plain; charset=utf-8",
                              "not found\n");
        }
    } else if (!strcmp(cl->method, "PUT")) {
        if (!strcmp(path, "/upload")) {
            handleUpload(cl, query, headEnd, &h);
        } else {
            sendSmallResponse(cl, 404, "text/plain; charset=utf-8",
                              "not found\n");
        }
    } else if (!strcmp(cl->method, "HEAD")) {
        /* answer like GET but with an empty body via 204 for simplicity */
        sendNoContent(cl);
    } else {
        sendSmallResponse(cl, 405, "text/plain; charset=utf-8",
                          "method not allowed\n");
    }
}

/* ------------------------------------------------------------------------- */
/* client lifecycle                                                          */
/* ------------------------------------------------------------------------- */

static void clientFree(WifiClient *cl, const char *reason)
{
    if (!cl || cl->fd < 0) return;
    if (cl->state == CS_UPLOAD && cl->file) {
        fclose(cl->file);
        cl->file = NULL;
        remove(cl->upPart);
        appLog("wifi: upload aborted name=%s got=%llu/%llu",
               cl->upName, (unsigned long long)cl->upWritten,
               (unsigned long long)cl->upTotal);
    } else if (cl->file) {
        fclose(cl->file);
        cl->file = NULL;
    }
    if (cl->txUseHtml) releaseIndexBody();
    appLog("wifi: conn close %s:%u slot=%d reason=%s reqrx=%d body=%llu",
           cl->peerIp, (unsigned)cl->peerPort, cl->slot,
           reason ? reason : "?", cl->rxLen,
           (unsigned long long)cl->respBytes);
    shutdown(cl->fd, SHUT_RDWR);
    closesocket(cl->fd);
    memset(cl, 0, sizeof(*cl));
    cl->fd = -1;
    cl->state = CS_FREE;
}

static void clientInit(WifiClient *cl, int slot, int fd,
                       const struct sockaddr_in *addr, u64 now)
{
    memset(cl, 0, sizeof(*cl));
    cl->fd = fd;
    cl->slot = slot;
    cl->state = CS_HEADER;
    cl->openedMs = now;
    cl->lastIoMs = now;
    cl->peerPort = ntohs(addr->sin_port);
    ipToString(addr->sin_addr.s_addr, cl->peerIp, sizeof(cl->peerIp));
    appLog("wifi: conn open %s:%u slot=%d", cl->peerIp,
           (unsigned)cl->peerPort, slot);
}

static int clientFreeSlot(void)
{
    for (int i = 0; i < WIFI_MAX_CLIENTS; i++) {
        if (s_clients[i].fd < 0) return i;
    }
    return -1;
}

/* If all slots are taken, evict the oldest connection that has not sent a
 * single byte yet (browser preconnect/speculative sockets).  This makes the
 * real page request win over idle sockets. */
static int clientEvictIdle(void)
{
    int best = -1;
    u64 oldest = 0;
    for (int i = 0; i < WIFI_MAX_CLIENTS; i++) {
        WifiClient *cl = &s_clients[i];
        if (cl->fd < 0 || cl->state != CS_HEADER || cl->rxLen != 0) continue;
        if (best < 0 || cl->openedMs < oldest) {
            best = i;
            oldest = cl->openedMs;
        }
    }
    if (best >= 0) clientFree(&s_clients[best], "evict idle");
    return best;
}

/* ------------------------------------------------------------------------- */
/* client I/O pumps                                                          */
/* ------------------------------------------------------------------------- */

static int sendChunk(WifiClient *cl, const unsigned char *data, int len,
                     int *budget)
{
    if (len <= 0 || *budget <= 0) return 0;
    int want = (len < *budget) ? len : *budget;
    int n = send(cl->fd, data, (size_t)want, 0);
    if (n > 0) {
        *budget -= n;
        cl->lastIoMs = appNowMs();
        return n;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
    noteFail("resp send fail");
    appLog("wifi: send err slot=%d errno=%d", cl->slot, errno);
    clientFree(cl, "send error");
    return -1;
}

static void txPump(WifiClient *cl, u64 now, int budget)
{
    (void)now;
    while (budget > 0 && cl->state == CS_TX) {
        if (cl->txStage == TX_HEAD) {
            int n = sendChunk(cl, (const unsigned char *)cl->txHead + cl->txHeadOff,
                              cl->txHeadLen - cl->txHeadOff, &budget);
            if (n <= 0) return;
            cl->txHeadOff += n;
            if (cl->txHeadOff >= cl->txHeadLen) {
                cl->txStage = (cl->txBodyLen > 0) ? TX_BODY
                                                  : (cl->txHasFile ? TX_FILE
                                                                   : TX_DONE);
            }
        } else if (cl->txStage == TX_BODY) {
            int n = sendChunk(cl, cl->txBody + cl->txBodyOff,
                              cl->txBodyLen - cl->txBodyOff, &budget);
            if (n <= 0) return;
            cl->txBodyOff += n;
            if (cl->txBodyOff >= cl->txBodyLen) {
                cl->txStage = cl->txHasFile ? TX_FILE : TX_DONE;
            }
        } else if (cl->txStage == TX_FILE) {
            if (cl->fileBufLen == 0) {
                size_t want = sizeof(cl->io);
                if ((u64)want > cl->fileRemain) want = (size_t)cl->fileRemain;
                if (want == 0) {
                    cl->txStage = TX_DONE;
                    continue;
                }
                size_t got = fread(cl->io, 1, want, cl->file);
                if (got == 0) {
                    noteFail("file read fail");
                    appLog("wifi: file read failed slot=%d", cl->slot);
                    clientFree(cl, "file read error");
                    return;
                }
                cl->fileBufLen = (int)got;
                cl->fileBufOff = 0;
                cl->fileRemain -= (u64)got;
            }
            int n = sendChunk(cl, cl->io + cl->fileBufOff,
                              cl->fileBufLen - cl->fileBufOff, &budget);
            if (n <= 0) return;
            cl->fileBufOff += n;
            if (cl->fileBufOff >= cl->fileBufLen) cl->fileBufLen = 0;
        } else {
            break;
        }
    }
    if (cl->state == CS_TX && cl->txStage == TX_DONE) {
        clientFree(cl, "done");
    }
}

static void uploadPump(WifiClient *cl, u64 now)
{
    int budget = WIFI_RECV_BUDGET;
    while (cl->upRemain > 0 && budget > 0) {
        size_t want = sizeof(cl->io);
        if ((u64)want > cl->upRemain) want = (size_t)cl->upRemain;
        if ((u64)want > (u64)budget) want = (size_t)budget;
        int n = recv(cl->fd, cl->io, want, 0);
        if (n > 0) {
            cl->lastIoMs = now;
            if (fwrite(cl->io, 1, (size_t)n, cl->file) != (size_t)n) {
                noteFail("upload write fail");
                appLog("wifi: upload write failed name=%s", cl->upName);
                fclose(cl->file);
                cl->file = NULL;
                remove(cl->upPart);
                sendSmallResponse(cl, 500, "text/plain; charset=utf-8",
                                  "write failed\n");
                return;
            }
            cl->upWritten += (u64)n;
            cl->upRemain -= (u64)n;
            budget -= n;
        } else if (n == 0) {
            clientFree(cl, "upload closed");
            return;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            appLog("wifi: recv err slot=%d errno=%d", cl->slot, errno);
            clientFree(cl, "upload recv error");
            return;
        }
    }
    if (cl->upRemain == 0) finishUpload(cl);
}

static void headerPump(WifiClient *cl, u64 now)
{
    int space = (int)sizeof(cl->rx) - cl->rxLen;
    if (space <= 0) {
        noteFail("req too large");
        sendSmallResponse(cl, 431, "text/plain; charset=utf-8",
                          "header too large\n");
        return;
    }
    int n = recv(cl->fd, cl->rx + cl->rxLen, (size_t)space, 0);
    if (n > 0) {
        cl->rxLen += n;
        cl->lastIoMs = now;
    } else if (n == 0) {
        clientFree(cl, "client closed");
        return;
    } else {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
        appLog("wifi: recv err slot=%d errno=%d", cl->slot, errno);
        clientFree(cl, "recv error");
        return;
    }
    int headEnd = findHeaderEnd(cl->rx, cl->rxLen);
    if (headEnd < 0) {
        if (cl->rxLen >= WIFI_MAX_HEADER) {
            noteFail("req too large");
            sendSmallResponse(cl, 431, "text/plain; charset=utf-8",
                              "header too large\n");
        }
        return;
    }
    dispatchRequest(cl, headEnd);
}

/* ------------------------------------------------------------------------- */
/* server lifecycle                                                          */
/* ------------------------------------------------------------------------- */

static void setNonBlock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static bool openListen(void)
{
    if (s_listen >= 0) return true;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        appLog("wifi: socket failed errno=%d", errno);
        return false;
    }
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(WIFI_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) < 0) {
        appLog("wifi: bind %d failed errno=%d", WIFI_PORT, errno);
        closesocket(fd);
        return false;
    }
    if (listen(fd, WIFI_MAX_CLIENTS + 4) < 0) {
        appLog("wifi: listen failed errno=%d", errno);
        closesocket(fd);
        return false;
    }
    setNonBlock(fd);
    s_listen = fd;
    return true;
}

static void closeListen(void)
{
    if (s_listen >= 0) {
        closesocket(s_listen);
        s_listen = -1;
    }
}

static void closeAllClients(const char *reason)
{
    for (int i = 0; i < WIFI_MAX_CLIENTS; i++) {
        if (s_clients[i].fd >= 0) clientFree(&s_clients[i], reason);
    }
}

static u32 readLocalIp(void)
{
    struct in_addr ip, mask, bcast;
    memset(&ip, 0, sizeof(ip));
    memset(&mask, 0, sizeof(mask));
    memset(&bcast, 0, sizeof(bcast));
    if (SOCU_GetIPInfo(&ip, &mask, &bcast) == 0 && ip.s_addr != 0) {
        return ip.s_addr;
    }
    return (u32)gethostid();
}

static void tryIpAndReady(void)
{
    u32 ip = readLocalIp();
    if (!ip) return;
    ipToString(ip, s_ip, sizeof(s_ip));
    snprintf(s_url, sizeof(s_url), "http://%s:%d/", s_ip, WIFI_PORT);
    if (!qrEncode(s_url, &s_qr)) {
        s_qr.size = 0;
        appLog("wifi: qr encode failed url=%s", s_url);
    }
    s_state = WS_READY;
    appLog("wifi: server ready ip=%s url=%s", s_ip, s_url);
}

static void setError(const char *msg)
{
    s_state = WS_ERROR;
    snprintf(s_error, sizeof(s_error), "%s", msg);
    appLog("wifi: enter state=error reason=%s", msg);
}

static void ensureDirs(void)
{
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/books", 0777);
    mkdir(WIFI_BOOK_DIR, 0777);
    mkdir("sdmc:/music", 0777);
}

/* Make the SOC session available: initialized at most once, kept alive until
 * wifiTransferExit().  A failed initialization is retried on the next Enter. */
static bool ensureSoc(void)
{
    if (s_socReady) return true;
    if (s_socMem) {
        free(s_socMem);
        s_socMem = NULL;
    }
    s_socMem = (u32 *)memalign(0x1000, WIFI_SOC_BUF_SIZE);
    if (!s_socMem) {
        setError("内存不足：无法分配网络缓冲");
        return false;
    }
    Result rc = socInit(s_socMem, WIFI_SOC_BUF_SIZE);
    if (R_FAILED(rc)) {
        appLog("wifi: socInit failed rc=0x%08lX", (unsigned long)(u32)rc);
        free(s_socMem);
        s_socMem = NULL;
        setError("无法启动网络服务（模拟器无网络 / 未连 WiFi）");
        return false;
    }
    s_socReady = true;
    appLog("wifi: soc ready (kept until app exit)");
    return true;
}

/* ------------------------------------------------------------------------- */
/* network poll                                                              */
/* ------------------------------------------------------------------------- */

static void acceptClients(u64 now)
{
    if (s_listen < 0) return;
    for (int i = 0; i < WIFI_MAX_ACCEPTS; i++) {
        struct sockaddr_in addr;
        socklen_t alen = (socklen_t)sizeof(addr);
        int fd = accept(s_listen, (struct sockaddr *)&addr, &alen);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (now - s_lastAcceptErrMs > 1000) {
                s_lastAcceptErrMs = now;
                appLog("wifi: accept errno=%d", errno);
            }
            break;
        }
        int slot = clientFreeSlot();
        if (slot < 0) slot = clientEvictIdle();
        if (slot < 0) {
            char peer[24];
            ipToString(addr.sin_addr.s_addr, peer, sizeof(peer));
            appLog("wifi: conn reject full %s", peer);
            shutdown(fd, SHUT_RDWR);
            closesocket(fd);
            continue;
        }
        setNonBlock(fd);
        int yes = 1;
        setsockopt(fd, SOL_TCP, TCP_NODELAY, &yes, sizeof(yes));
        clientInit(&s_clients[slot], slot, fd, &addr, now);
    }
}

static void serviceClient(WifiClient *cl, u64 now)
{
    switch (cl->state) {
    case CS_HEADER:
        if (now - cl->lastIoMs > WIFI_IDLE_TIMEOUT_MS) {
            appLog("wifi: timeout slot=%d state=header idle=%llums", cl->slot,
                   (unsigned long long)(now - cl->lastIoMs));
            clientFree(cl, "idle timeout");
            return;
        }
        headerPump(cl, now);
        break;
    case CS_UPLOAD:
        if (now - cl->lastIoMs > WIFI_UPLOAD_TIMEOUT_MS) {
            appLog("wifi: timeout slot=%d state=upload idle=%llums", cl->slot,
                   (unsigned long long)(now - cl->lastIoMs));
            clientFree(cl, "upload timeout");
            return;
        }
        uploadPump(cl, now);
        break;
    case CS_TX:
        if (now - cl->lastIoMs > WIFI_TX_TIMEOUT_MS) {
            appLog("wifi: timeout slot=%d state=tx idle=%llums", cl->slot,
                   (unsigned long long)(now - cl->lastIoMs));
            clientFree(cl, "tx timeout");
            return;
        }
        txPump(cl, now, WIFI_SEND_BUDGET);
        break;
    default:
        clientFree(cl, "bad state");
        break;
    }
}

static void netPoll(u64 now)
{
    if (s_listen < 0) return;
    acceptClients(now);
    for (int i = 0; i < WIFI_MAX_CLIENTS; i++) {
        if (s_clients[i].fd >= 0) serviceClient(&s_clients[i], now);
    }
}

/* ------------------------------------------------------------------------- */
/* public API - lifecycle                                                    */
/* ------------------------------------------------------------------------- */

static void resetSessionState(void)
{
    s_receivedTotal = 0;
    s_recvHead = 0;
    s_recvStored = 0;
    s_scroll = 0;
    s_lastScrollMs = 0;
    s_reqCount = 0;
    s_lastReqMethod[0] = 0;
    s_lastReqPath[0] = 0;
    s_lastRespCode = 0;
    s_lastRespBytes = 0;
    s_lastFail[0] = 0;
    s_lastFailMs = 0;
}

void wifiTransferInit(void)
{
    s_state = WS_OFF;
    s_wantsExit = false;
    s_socMem = NULL;
    s_socReady = false;
    s_listen = -1;
    s_ip[0] = 0;
    s_url[0] = 0;
    s_error[0] = 0;
    s_connMsg[0] = 0;
    s_lastIpTryMs = 0;
    s_lastAcceptErrMs = 0;
    resetSessionState();
    s_qr.size = 0;
    s_htmlLen = 0;
    s_htmlUsers = 0;
    s_htmlBuiltMs = 0;
    for (int i = 0; i < WIFI_MAX_CLIENTS; i++) {
        memset(&s_clients[i], 0, sizeof(s_clients[i]));
        s_clients[i].fd = -1;
        s_clients[i].state = CS_FREE;
        s_clients[i].slot = i;
    }
}

void wifiTransferEnter(void)
{
    s_wantsExit = false;
    resetSessionState();
    s_url[0] = 0;
    s_ip[0] = 0;
    s_error[0] = 0;
    s_qr.size = 0;
    closeAllClients("re-enter");
    closeListen();
    s_htmlLen = 0;                 /* force a fresh book list for this session */
    s_htmlUsers = 0;
    s_state = WS_CONNECTING;
    snprintf(s_connMsg, sizeof(s_connMsg), "正在启动网络服务…");
    ensureDirs();

    /* The QR encoder self test is independent of the network: it must be
     * visible in the debug log even when socInit() fails in an emulator. */
    {
        char detail[160];
        detail[0] = 0;
        bool qrOk = qrSelfTest(detail, sizeof(detail));
        appLog("wifi: qr selftest %s %s", qrOk ? "ok" : "FAILED", detail);
    }

    appLog("wifi: enter port=%d", WIFI_PORT);

    if (!ensureSoc()) {
        return;
    }
    if (!openListen()) {
        setError("无法监听 8080 端口（网络不可用）");
        return;
    }

    u32 ip = readLocalIp();
    if (ip) {
        tryIpAndReady();
        appLog("wifi: enter ip=%s url=%s", s_ip, s_url);
    } else {
        s_lastIpTryMs = appNowMs();
        snprintf(s_connMsg, sizeof(s_connMsg), "正在等待 WiFi 连接…");
        appLog("wifi: enter ip=0.0.0.0 url= state=connecting");
    }
}

void wifiTransferLeave(void)
{
    closeAllClients("leave");
    closeListen();
    /* SOC session stays alive until wifiTransferExit() (app exit): repeated
     * SOC init/exit cycles were unstable on real hardware. */
    appLog("wifi: leave recv=%d soc=%s", s_receivedTotal,
           s_socReady ? "kept" : "off");
    s_state = WS_OFF;
    s_wantsExit = false;
    s_ip[0] = 0;
    s_url[0] = 0;
    s_qr.size = 0;
    s_error[0] = 0;
}

void wifiTransferExit(void)
{
    closeAllClients("exit");
    closeListen();
    if (s_socReady) {
        socExit();
        s_socReady = false;
    }
    if (s_socMem) {
        free(s_socMem);
        s_socMem = NULL;
    }
    appLog("wifi: exit recv=%d", s_receivedTotal);
    s_state = WS_OFF;
    s_wantsExit = false;
    s_ip[0] = 0;
    s_url[0] = 0;
    s_qr.size = 0;
    s_error[0] = 0;
}

/* ------------------------------------------------------------------------- */
/* public API - update                                                       */
/* ------------------------------------------------------------------------- */

static void handleScrollInput(u32 down, u32 held, u64 now)
{
    int dir = 0;
    if (down & KEY_DUP) {
        dir = 1;
    } else if (down & KEY_DDOWN) {
        dir = -1;
    } else if (held & KEY_DUP) {
        if (now - s_lastScrollMs > 140) dir = 1;
    } else if (held & KEY_DDOWN) {
        if (now - s_lastScrollMs > 140) dir = -1;
    }
    if (!dir) return;
    s_lastScrollMs = now;
    int maxScroll = s_recvStored - 1;
    if (maxScroll < 0) maxScroll = 0;
    s_scroll += dir;
    if (s_scroll > maxScroll) s_scroll = maxScroll;
    if (s_scroll < 0) s_scroll = 0;
}

void wifiTransferUpdate(u32 down, u32 held, const touchPosition *touch)
{
    if (s_state == WS_OFF) return;
    const u64 now = appNowMs();

    if (down & KEY_B) s_wantsExit = true;
    if (touch && (down & KEY_TOUCH)) {
        float lx = 0.0f, ly = 0.0f;
        if (rdTouchToLogical(touch, &lx, &ly)) {
            const float bx = rdLogW() - 72.0f;
            const float by = rdLogH() - 26.0f;
            if (lx >= bx && lx <= bx + WIFI_BTN_W &&
                ly >= by && ly <= by + WIFI_BTN_H) {
                s_wantsExit = true;
            }
        }
    }
    handleScrollInput(down, held, now);

    if (s_state == WS_ERROR) return;

    if (s_state == WS_CONNECTING) {
        if (now - s_lastIpTryMs >= 1000) {
            s_lastIpTryMs = now;
            u32 ip = readLocalIp();
            if (ip) tryIpAndReady();
        }
        return;
    }
    if (s_state == WS_READY) netPoll(now);
}

bool wifiTransferWantsExit(void)
{
    return s_wantsExit;
}

const char *wifiTransferStatusToken(void)
{
    switch (s_state) {
    case WS_CONNECTING: return "connecting";
    case WS_READY:      return "ready";
    case WS_ERROR:      return "error";
    default:            return "off";
    }
}

const char *wifiTransferUrl(void)
{
    return s_url;
}

int wifiTransferReceivedCount(void)
{
    return s_receivedTotal;
}

/* ------------------------------------------------------------------------- */
/* drawing helpers                                                           */
/* ------------------------------------------------------------------------- */

static void drawCard(float x, float y, float w, float h)
{
    rdRect(x, y + 1.0f, w, h, TH_CARD_SHADOW);
    rdRect(x, y, w, h, TH_CARD_LINE);
    rdRect(x + 1.0f, y + 1.0f, w - 2.0f, h - 2.0f, TH_CARD);
}

static const WifiClient *activeUpload(void)
{
    for (int i = 0; i < WIFI_MAX_CLIENTS; i++) {
        if (s_clients[i].fd >= 0 && s_clients[i].state == CS_UPLOAD) {
            return &s_clients[i];
        }
    }
    return NULL;
}

static int connectedClients(void)
{
    int n = 0;
    for (int i = 0; i < WIFI_MAX_CLIENTS; i++) {
        if (s_clients[i].fd >= 0) n++;
    }
    return n;
}

static const WifiRecv *recvAt(int i)
{
    if (i < 0 || i >= s_recvStored) return NULL;
    int idx = (s_recvHead - 1 - i) % WIFI_RECV_LIST;
    if (idx < 0) idx += WIFI_RECV_LIST;
    return &s_recvList[idx];
}

/* ------------------------------------------------------------------------- */
/* public API - drawing (rotation 0)                                         */
/* ------------------------------------------------------------------------- */

static void drawTopHintBar(void)
{
    const float W = rdLogW();
    const float H = rdLogH();
    rdRect(0, H - 26.0f, W, 26.0f, WIFI_HINT_BG);
    textSetSize(12);
    textDraw("B 返回 · 手机/电脑需和 3DS 在同一 WiFi", 10, H - 19.0f, TH_WHITE);
}

static void drawTopError(void)
{
    const float W = rdLogW();
    drawCard(16, 36, W - 32, 150);
    textSetSize(18);
    textDraw("WiFi 暂时不可用", 30, 50, TH_WARN);
    textSetSize(14);
    textDrawFit(s_error, 30, 80, W - 60, TH_INK);
    textSetSize(12);
    textDraw("· 模拟器通常没有可用网络", 30, 108, TH_MUTED);
    textDraw("· 真机请确认已连接 WiFi（仅支持 2.4GHz）", 30, 126, TH_MUTED);
    textDraw("· 路由器请关闭 AP 隔离 / 访客网络", 30, 144, TH_MUTED);
    textSetSize(14);
    textDraw("按 B 返回书架", 30, 168, TH_ACCENT);
}

static void drawTopMain(void)
{
    const float W = rdLogW();

    /* QR code card (white paper + dark modules) */
    drawCard(10, 30, 172, 178);
    if (s_state == WS_READY && s_qr.size >= 21) {
        const float mp = 150.0f / (float)(s_qr.size + 2 * QR_QUIET_MODULES);
        const float side = (float)(s_qr.size + 2 * QR_QUIET_MODULES) * mp;
        const float qx = 10.0f + (172.0f - side) * 0.5f;
        const float qy = 30.0f + (178.0f - side) * 0.5f;
        qrDraw(&s_qr, qx, qy, mp, WIFI_QR_DARK, TH_WHITE);
    } else {
        textSetSize(14);
        textDrawCenter("二维码生成中", 96, 100, TH_MUTED);
        char dots[8];
        int n = (int)((appNowMs() / 350) % 4);
        snprintf(dots, sizeof(dots), "%.*s", n, "....");
        textSetSize(14);
        textDrawCenter(dots, 96, 124, TH_ACCENT);
    }

    /* right column */
    const float x = 194.0f;
    const float rightW = W - x - 12.0f;
    const bool ready = (s_state == WS_READY);
    rdRect(x, 44, 8, 8, ready ? TH_OK : TH_WARN);
    textSetSize(14);
    textDraw(ready ? "已就绪" : "连接中", x + 14, 40, TH_INK);

    if (ready) {
        textSetSize(12);
        textDraw("手机浏览器打开或直接扫码", x, 62, TH_MUTED);
        textSetSize(14);
        textDrawFit(s_url, x, 78, rightW, TH_ACCENT);
        textSetSize(14);
        textDraw("1 手机连同一 WiFi", x, 106, TH_INK);
        textDraw("2 扫码打开网页", x, 128, TH_INK);
        textDraw("3 上传电子书 / MP3", x, 150, TH_INK);

        /* v1.7.1 diagnostics: visible without reading debug.log */
        char diag[72];
        snprintf(diag, sizeof(diag), "请求 %d · 接收 %d · 连接 %d",
                 s_reqCount, s_receivedTotal, connectedClients());
        textSetSize(12);
        textDrawFit(diag, x, 172, rightW, TH_MUTED);

        char last[96];
        uint32_t lastColor = TH_MUTED;
        if (s_lastFail[0] && appNowMs() - s_lastFailMs < 20000) {
            snprintf(last, sizeof(last), "最近: %s", s_lastFail);
            lastColor = TH_WARN;
        } else if (s_lastRespCode != 0) {
            snprintf(last, sizeof(last), "最近: %s %s %d",
                     s_lastReqMethod[0] ? s_lastReqMethod : "?",
                     s_lastReqPath[0] ? s_lastReqPath : "/",
                     s_lastRespCode);
            lastColor = TH_INK_DIM;
        } else {
            snprintf(last, sizeof(last), "最近: 等待手机请求…");
        }
        textSetSize(12);
        textDrawFit(last, x, 188, rightW, lastColor);
    } else {
        textSetSize(14);
        textDrawFit(s_connMsg, x, 64, rightW, TH_INK_DIM);
        textSetSize(12);
        textDraw("首次启动约需 1 秒", x, 92, TH_MUTED);
        textDraw("请确认 3DS 已连接 WiFi", x, 112, TH_MUTED);
        textDraw("手机需在同一局域网", x, 132, TH_MUTED);
    }
}

void wifiTransferDrawTop(void)
{
    const float W = rdLogW();
    const float H = rdLogH();
    rdRect(0, 0, W, H, TH_BG);
    uiTopBar("WiFi 传书", "端口 8080", false);

    if (s_state == WS_OFF) {
        drawCard(20, 50, W - 40, 100);
        textSetSize(16);
        textDraw("WiFi 传书未启动", 34, 66, TH_INK);
        textSetSize(12);
        textDraw("请从书架菜单重新进入", 34, 96, TH_MUTED);
    } else if (s_state == WS_ERROR) {
        drawTopError();
    } else {
        drawTopMain();
    }
    drawTopHintBar();
}

void wifiTransferDrawBottom(void)
{
    const float W = rdLogW();
    const float H = rdLogH();
    rdRect(0, 0, W, H, TH_BG);

    textSetSize(16);
    textDraw("接收记录", 12, 6, TH_INK);
    char counter[48];
    const WifiClient *up = activeUpload();
    if (up) {
        snprintf(counter, sizeof(counter), "正在接收…");
    } else {
        snprintf(counter, sizeof(counter), "已接收 %d 个", s_receivedTotal);
    }
    textSetSize(12);
    textDrawRight(counter, W - 12, 9, TH_MUTED);

    drawCard(10, 28, W - 20, 160);
    const float cardY = 28.0f;
    int rows;
    float rowTop;

    if (up) {
        textSetSize(14);
        textDraw("正在接收", 22, cardY + 8, TH_ACCENT);
        textDrawFit(up->upName, 22, cardY + 30, W - 44, TH_INK);
        float pct = 0.0f;
        if (up->upTotal > 0) {
            pct = (float)((double)up->upWritten / (double)up->upTotal);
        }
        if (pct < 0.0f) pct = 0.0f;
        if (pct > 1.0f) pct = 1.0f;
        rdRect(22, cardY + 52, W - 44, 10, TH_CARD_LINE);
        rdRect(22, cardY + 52, (W - 44) * pct, 10, TH_ACCENT);
        char doneStr[32], totalStr[32], line[96];
        formatBytes(up->upWritten, doneStr, sizeof(doneStr));
        formatBytes(up->upTotal, totalStr, sizeof(totalStr));
        snprintf(line, sizeof(line), "%d%%   %s / %s",
                 (int)(pct * 100.0f + 0.5f), doneStr, totalStr);
        textSetSize(12);
        textDraw(line, 22, cardY + 66, TH_MUTED);
        rows = 3;
        rowTop = cardY + 88;
    } else {
        rows = 7;
        rowTop = cardY + 8;
    }

    if (s_recvStored == 0) {
        if (!up) {
            textSetSize(14);
            textDrawCenter("等待手机上传…", W * 0.5f, cardY + 54, TH_MUTED);
            textSetSize(12);
            textDrawCenter("扫描上方二维码打开网页", W * 0.5f, cardY + 82, TH_MUTED);
            textDrawCenter("上传后自动保存到 SD 卡", W * 0.5f, cardY + 102, TH_MUTED);
        }
    } else {
        for (int i = 0; i < rows; i++) {
            const WifiRecv *r = recvAt(s_scroll + i);
            if (!r) break;
            float y = rowTop + (float)i * 20.0f;
            rdRect(22, y + 2, 4, 14, r->toMusic ? TH_OK : TH_ACCENT);
            textSetSize(12);
            textDrawFit(r->name, 32, y + 2, W - 150, TH_INK);
            char sizeStr[32];
            formatBytes(r->size, sizeStr, sizeof(sizeStr));
            textDrawRight(sizeStr, W - 22, y + 2, TH_MUTED);
        }
        if (s_recvStored > rows) {
            textSetSize(12);
            textDrawRight("↑↓ 滚动", W - 22, cardY + 160 - 16, TH_MUTED);
        }
    }

    /* summary line under the card */
    if (s_receivedTotal > 0) {
        const WifiRecv *last = recvAt(0);
        char sizeStr[32], line[200];
        if (last) {
            formatBytes(last->size, sizeStr, sizeof(sizeStr));
            snprintf(line, sizeof(line), "最近上传: %s（%s）", last->name,
                     sizeStr);
        } else {
            snprintf(line, sizeof(line), "最近上传: -");
        }
        textSetSize(12);
        textDrawFit(line, 12, 194, W - 24, TH_INK_DIM);
    } else {
        textSetSize(12);
        textDraw("暂无接收记录，上传后显示在这里", 12, 194, TH_MUTED);
    }

    /* dark hint bar + touch return button */
    rdRect(0, H - 30, W, 30, WIFI_HINT_BG);
    textSetSize(12);
    textDraw("扫码 → 上传 → 自动保存", 10, H - 22, TH_WHITE);
    const float bx = W - 72.0f;
    const float by = H - 26.0f;
    rdRect(bx, by, WIFI_BTN_W, WIFI_BTN_H, TH_ACCENT);
    textSetSize(12);
    textDrawCenter("返回", bx + WIFI_BTN_W * 0.5f, by + 3, TH_WHITE);
}
