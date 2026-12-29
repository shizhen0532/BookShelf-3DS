/*
 * scan.c - SD card library scan, library.txt cache and progress.txt store.
 *
 * Scan is metadata-only: EPUB reads container.xml + OPF only, MOBI reads the
 * PalmDB table + record 0 (MOBI header/EXTH) only, TXT decodes at most the
 * first 4 KiB, CBZ/ZIP only lists entries; no book is fully decoded and no
 * image is decoded. Books are deduped by path and sorted by title.
 */
#include "doc_priv.h"
#include "doc_mobi.h"

#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define SCAN_MAX_DEPTH        3
#define LIB_CACHE_PATH        "sdmc:/3ds/Reader/library.txt"
#define PROGRESS_PATH         "sdmc:/3ds/Reader/progress.txt"
#define LIB_HEADER            "LIBSHELF1"
#define LIB_CACHE_CAP         (4u * 1024u * 1024u)
#define PROGRESS_CAP          (512u * 1024u)
#define SCAN_CB_EVERY         8

static const char *const kScanRoots[] = {
    "sdmc:/books",
    "sdmc:/novels",
    "sdmc:/小说",
    "sdmc:/3ds/Reader/books",
};

static bool isSystemName(const char *name)
{
    static const char *const kNames[] = {
        "System Volume Information", "$RECYCLE.BIN", "Nintendo 3DS",
        "lost+found",                "__MACOSX",
    };
    for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); i++) {
        if (strcasecmp(name, kNames[i]) == 0)
            return true;
    }
    return false;
}

static void copyTrunc(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0)
        return;
    dst[0] = 0;
    if (!src)
        return;
    size_t i = 0;
    while (src[i]) {
        uint32_t cp;
        int n = docUtf8Decode(src + i, &cp);
        if (i + (size_t)n > cap - 1)
            break;
        memcpy(dst + i, src + i, (size_t)n);
        i += (size_t)n;
    }
    dst[i] = 0;
}

static void baseNoExt(const char *path, char *out, size_t cap)
{
    const char *base = docPathBase(path);
    char tmp[BOOK_TITLE_MAX];
    copyTrunc(tmp, sizeof(tmp), base);
    char *dot = strrchr(tmp, '.');
    if (dot && dot != tmp)
        *dot = 0;
    copyTrunc(out, cap, tmp);
}

static void metaFromPath(BookMeta *meta, const char *path, BookKind kind,
                         uint64_t size)
{
    memset(meta, 0, sizeof(*meta));
    snprintf(meta->path, sizeof(meta->path), "%s", path);
    meta->kind = kind;
    meta->file_size = size;
    meta->volume = -1;      /* v1.4: no parsed volume yet */
    meta->vol_rank = 1;     /* treat unknown as "extra" until classified */
    meta->cat_id = 0xFFFF;  /* v1.4: not assigned to a category yet */
    baseNoExt(path, meta->title, sizeof(meta->title));
}

static bool isTitleSpaceCp(uint32_t cp)
{
    return cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' ||
           cp == 0x3000 || cp == 0x00A0 || cp == 0xFEFF;
}

static void trimTitleRange(const char *s, size_t *start, size_t *end)
{
    while (*start < *end) {
        uint32_t cp;
        int n = docUtf8Decode(s + *start, &cp);
        if (n <= 0 || !isTitleSpaceCp(cp))
            break;
        *start += (size_t)n;
    }
    while (*end > *start) {
        size_t prev = *end - 1;
        while (prev > *start && ((unsigned char)s[prev] & 0xC0) == 0x80)
            prev--;
        uint32_t cp;
        int n = docUtf8Decode(s + prev, &cp);
        if (n <= 0 || prev + (size_t)n > *end || !isTitleSpaceCp(cp))
            break;
        *end = prev;
    }
}

/* ------------------------------------------------------------------------- */
/* automatic series classification (v1.4)                                    */
/* ------------------------------------------------------------------------- */
/* Derives a series key + volume number + rank from a display title. The title
 * is either filename-derived ("魔女之旅 - 01", "魔女之旅 01_Unknown_24hbook")
 * or comes from EPUB metadata after a peek ("魔女之旅 学园物语 第1卷"). */

#define AUTO_MAX_CP     160                     /* codepoints inspected   */
#define AUTO_NUM_MAX    1000000000000000ull     /* numeral saturation      */
#define AUTO_VOLUME_MAX 9999

/* --- codepoint predicates ------------------------------------------------ */

static bool autoIsDigit(uint32_t cp)
{
    return (cp >= '0' && cp <= '9') || (cp >= 0xFF10 && cp <= 0xFF19);
}

static int autoDigitValue(uint32_t cp)
{
    if (cp >= '0' && cp <= '9')
        return (int)(cp - '0');
    if (cp >= 0xFF10 && cp <= 0xFF19)
        return (int)(cp - 0xFF10);
    return -1;
}

/* 〇零一二三四五六七八九十百千两 */
static bool autoIsCnNumeral(uint32_t cp)
{
    switch (cp) {
    case 0x3007: case 0x96F6: case 0x4E00: case 0x4E8C: case 0x4E09:
    case 0x56DB: case 0x4E94: case 0x516D: case 0x4E03: case 0x516B:
    case 0x4E5D: case 0x5341: case 0x767E: case 0x5343: case 0x4E24:
        return true;
    default:
        return false;
    }
}

static int autoCnDigit(uint32_t cp)
{
    switch (cp) {
    case 0x3007: case 0x96F6: return 0;
    case 0x4E00: return 1;
    case 0x4E8C: case 0x4E24: return 2;
    case 0x4E09: return 3;
    case 0x56DB: return 4;
    case 0x4E94: return 5;
    case 0x516D: return 6;
    case 0x4E03: return 7;
    case 0x516B: return 8;
    case 0x4E5D: return 9;
    default: return -1;
    }
}

static int autoCnUnit(uint32_t cp)
{
    switch (cp) {
    case 0x5341: return 10;      /* 十 */
    case 0x767E: return 100;     /* 百 */
    case 0x5343: return 1000;    /* 千 */
    default: return 0;
    }
}

static bool autoIsNumeral(uint32_t cp)
{
    return autoIsDigit(cp) || autoIsCnNumeral(cp);
}

/* 卷册集部篇章节回话季 */
static bool autoIsVolumeSuffix(uint32_t cp)
{
    switch (cp) {
    case 0x5377: case 0x518C: case 0x96C6: case 0x90E8: case 0x7BC7:
    case 0x7AE0: case 0x56DE: case 0x8BDD: case 0x5B63:
        return true;
    default:
        return false;
    }
}

/* space / separator characters that may sit around a volume token */
static bool autoIsSeriesDelim(uint32_t cp)
{
    switch (cp) {
    case ' ': case '\t': case '\r': case '\n': case 0x3000: case 0x00A0:
    case 0xFEFF: case '-': case '_': case '.': case 0x00B7: case '~':
    case 0xFF5E: case '#': case ':': case 0xFF1A: case ',': case 0xFF0C:
    case 0xFF08: case '(': case 0x3010: case '[':
        return true;
    default:
        return false;
    }
}

static bool autoIsOpenBracket(uint32_t cp)
{
    return cp == 0xFF08 || cp == '(' || cp == 0x3010 || cp == '[';
}

static bool autoIsCloseBracket(uint32_t cp)
{
    return cp == 0xFF09 || cp == ')' || cp == 0x3011 || cp == ']';
}

/* trailing characters removed from a series key */
static bool autoIsTrimCp(uint32_t cp)
{
    return isTitleSpaceCp(cp) || autoIsSeriesDelim(cp) || autoIsCloseBracket(cp) ||
           cp == 0x2022 || cp == 0x2014 || cp == 0x2013;
}

/* --- numeral parsing ----------------------------------------------------- */

static uint64_t autoNumAdd(uint64_t a, uint64_t b)
{
    if (b > AUTO_NUM_MAX || a > AUTO_NUM_MAX - b)
        return AUTO_NUM_MAX;
    return a + b;
}

static uint64_t autoNumMulAdd(uint64_t acc, uint64_t mul, uint64_t add)
{
    if (mul != 0 && acc > AUTO_NUM_MAX / mul)
        return AUTO_NUM_MAX;
    return autoNumAdd(acc * mul, add);
}

/* 十一=11, 二十四=24, 一百零三=103, "24"=24; mixed runs allowed. */
static uint64_t autoParseNumeral(const uint32_t *cps, int len)
{
    bool hasUnit = false;
    for (int i = 0; i < len; i++) {
        if (autoCnUnit(cps[i]) > 0) {
            hasUnit = true;
            break;
        }
    }
    uint64_t total = 0, cur = 0;
    for (int i = 0; i < len; i++) {
        int d = autoDigitValue(cps[i]);
        if (d < 0)
            d = autoCnDigit(cps[i]);
        const int unit = autoCnUnit(cps[i]);
        if (hasUnit) {
            if (unit > 0) {
                total = autoNumMulAdd(total, 1, (cur ? cur : 1) * (uint64_t)unit);
                cur = 0;
            } else if (d >= 0) {
                cur = autoNumMulAdd(cur, 10, (uint64_t)d);
            }
        } else if (d >= 0) {
            total = autoNumMulAdd(total, 10, (uint64_t)d);
        }
    }
    if (!hasUnit)
        return total;
    return autoNumAdd(total, cur);
}

static int autoClampVolume(uint64_t v)
{
    return v > AUTO_VOLUME_MAX ? AUTO_VOLUME_MAX : (int)v;
}

/* --- volume token search ------------------------------------------------- */

/* Returns the codepoint index where the series key ends (= first volume token
 * start) or -1 when the title has no volume token. */
static int autoFindVolumeToken(const uint32_t *cps, int n, int *volOut)
{
    for (int i = 0; i < n; i++) {
        const uint32_t cp = cps[i];
        /* (d) bracketed number anywhere: （3） (3) 【3】 [3] */
        if (autoIsOpenBracket(cp)) {
            int j = i + 1;
            const int first = j;
            while (j < n && autoIsDigit(cps[j]))
                j++;
            if (j > first && j < n && autoIsCloseBracket(cps[j]) && j - first <= 4) {
                *volOut = autoClampVolume(autoParseNumeral(cps + first, j - first));
                return i;
            }
            continue;
        }
        /* (a) 第 + numeral-run + optional volume suffix */
        if (cp == 0x7B2C) { /* 第 */
            int j = i + 1;
            const int first = j;
            while (j < n && autoIsNumeral(cps[j]))
                j++;
            if (j > first) {
                const bool afterOk = (j >= n) || autoIsVolumeSuffix(cps[j]) ||
                                     autoIsSeriesDelim(cps[j]) ||
                                     autoIsCloseBracket(cps[j]);
                if (afterOk) {
                    *volOut = autoClampVolume(autoParseNumeral(cps + first, j - first));
                    return i;
                }
            }
            continue;
        }
        /* (b) numeral-run immediately followed by a volume suffix char */
        if (autoIsNumeral(cp)) {
            int j = i + 1;
            while (j < n && autoIsNumeral(cps[j]))
                j++;
            if (j < n && autoIsVolumeSuffix(cps[j])) {
                *volOut = autoClampVolume(autoParseNumeral(cps + i, j - i));
                return i;
            }
        }
        /* (c) standalone delimited digit run, 1..4 digits */
        if (autoIsDigit(cp)) {
            int j = i + 1;
            while (j < n && autoIsDigit(cps[j]))
                j++;
            const int len = j - i;
            const bool beforeOk = (i == 0) || autoIsSeriesDelim(cps[i - 1]) ||
                                  isTitleSpaceCp(cps[i - 1]);
            const bool afterOk = (j >= n) || autoIsVolumeSuffix(cps[j]) ||
                                 autoIsSeriesDelim(cps[j]) ||
                                 autoIsCloseBracket(cps[j]) || isTitleSpaceCp(cps[j]);
            if (len >= 1 && len <= 4 && beforeOk && afterOk) {
                *volOut = autoClampVolume(autoParseNumeral(cps + i, len));
                return i;
            }
        }
    }
    return -1;
}

/* Secondary rule for titles like "学园物语3" / "三体2": a short digit run glued
 * to the end of a non-numeral character is treated as the volume. */
static int autoFindTailVolume(const uint32_t *cps, int n, int *volOut)
{
    if (n < 2)
        return -1;
    int j = n;
    while (j > 0 && autoIsDigit(cps[j - 1]))
        j--;
    const int len = n - j;
    if (len < 1 || len > 4 || j == 0)
        return -1;
    const uint32_t prev = cps[j - 1];
    if (prev == 0x7B2C || autoIsNumeral(prev) || autoIsSeriesDelim(prev) ||
        isTitleSpaceCp(prev) || autoIsOpenBracket(prev) || autoIsCloseBracket(prev))
        return -1;
    *volOut = autoClampVolume(autoParseNumeral(cps + j, len));
    return j;
}

/* --- parent folder / suffix-word fallbacks ------------------------------- */

static bool autoDirIsGeneric(const char *name)
{
    static const char *const kGeneric[] = {
        "books", "book", "novels", "novel", "小说", "小說", "reader",
        "3ds", "comics", "comic", "manga", "mangas", "轻小说", "輕小說",
        "downloads", "download", "library", "图集示例", "示例", "test",
        "testdata", "sdmc:", "bookshelf", "book shelf",
    };
    if (!name || !name[0])
        return true;
    for (size_t i = 0; i < sizeof(kGeneric) / sizeof(kGeneric[0]); i++) {
        if (strcasecmp(name, kGeneric[i]) == 0)
            return true;
    }
    return false;
}

/* Parent directory name of path when it is a meaningful series folder. */
static bool autoParentKey(const char *path, char *out, size_t cap)
{
    if (!out || cap == 0)
        return false;
    out[0] = 0;
    if (!path || !path[0])
        return false;
    char dir[BOOK_PATH_MAX];
    docPathDir(path, dir, sizeof(dir));
    if (!dir[0])
        return false;
    const char *base = docPathBase(dir);
    if (!base || !base[0] || autoDirIsGeneric(base))
        return false;
    copyTrunc(out, cap, base);
    return out[0] != 0;
}

/* 番外 / 短篇 / 外传 / 后记 / 特别篇 / 设定集 … (also traditional forms) */
static bool autoIsExtraTitle(const char *s)
{
    static const char *const kMarkers[] = {
        "短篇", "番外", "外传", "外傳", "后记", "後記", "特别篇", "特別篇",
        "设定集", "設定集", "前传", "前傳", "后日谈", "後日談",
    };
    if (!s || !s[0])
        return false;
    for (size_t i = 0; i < sizeof(kMarkers) / sizeof(kMarkers[0]); i++) {
        if (strstr(s, kMarkers[i]))
            return true;
    }
    return false;
}

/* --- key extraction helpers ---------------------------------------------- */

static int autoTrimEndCp(const uint32_t *cps, int endCp)
{
    while (endCp > 0 && autoIsTrimCp(cps[endCp - 1]))
        endCp--;
    return endCp;
}

/* Copy the [beginCp, endCp) range of title, keeping the output valid UTF-8. */
static void autoCopyCps(const char *title, int beginCp, int endCp, char *out,
                        size_t cap)
{
    if (!out || cap == 0)
        return;
    out[0] = 0;
    if (endCp <= beginCp)
        return;
    const char *s = title;
    int cp = 0;
    while (cp < beginCp && *s) {
        uint32_t c;
        int len = docUtf8Decode(s, &c);
        if (len <= 0)
            len = 1;
        s += len;
        cp++;
    }
    const char *start = s;
    while (cp < endCp && *s) {
        uint32_t c;
        int len = docUtf8Decode(s, &c);
        if (len <= 0)
            len = 1;
        s += len;
        cp++;
    }
    size_t n = (size_t)(s - start);
    if (n > cap - 1) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)start[n] & 0xC0) == 0x80)
            n--;
    }
    memcpy(out, start, n);
    out[n] = 0;
}

/* Parse one numeral run for libNaturalCompare. Returns the byte length of the
 * run and its numeric value (saturated) + raw codepoint count. */
static int autoNumeralRunBytes(const char *s, uint64_t *outValue, int *outRawLen)
{
    uint32_t buf[16];
    int stored = 0, raw = 0;
    const char *p = s;
    while (*p) {
        uint32_t cp;
        int len = docUtf8Decode(p, &cp);
        if (len <= 0)
            len = 1;
        if (!autoIsNumeral(cp))
            break;
        if (stored < (int)(sizeof(buf) / sizeof(buf[0])))
            buf[stored++] = cp;
        raw++;
        p += len;
    }
    *outValue = autoParseNumeral(buf, stored);
    if (outRawLen)
        *outRawLen = raw;
    return (int)(p - s);
}

/* True when the title consists only of a volume token ("1", "24", "第1卷",
 * "（3）"): the file name carries no series name, so EPUB metadata is needed. */
static bool autoBareVolumeTitle(const char *title)
{
    if (!title || !title[0])
        return false;
    uint32_t cps[AUTO_MAX_CP];
    int n = 0;
    for (const char *s = title; *s && n < AUTO_MAX_CP;) {
        uint32_t cp;
        int len = docUtf8Decode(s, &cp);
        if (len <= 0)
            len = 1;
        cps[n++] = cp;
        s += len;
    }
    if (n == 0)
        return false;
    int vol = -1;
    int tok = autoFindVolumeToken(cps, n, &vol);
    if (tok < 0)
        tok = autoFindTailVolume(cps, n, &vol);
    return tok == 0;
}

/* ------------------------------------------------------------------------- */
/* autoParseSeries: title -> series key + volume + rank                      */
/* ------------------------------------------------------------------------- */
/* Volume token kinds, first match scanning left to right:
 *   (a) 第 + numeral-run + optional suffix (卷册集部篇章节回话季),
 *   (b) numeral-run immediately followed by such a suffix char,
 *   (c) standalone 1..4 digit run delimited on both sides,
 *   (d) bracketed number （N） (N) 【N】 anywhere,
 *   (e) fallback: digit run glued to the end of a word ("学园物语3").
 * key = text before the token, trailing separators trimmed. When that is empty
 * the parent folder name is used (unless generic). No token:
 *   key = trimmed full title, except for a short suffix-only word (番外/短篇…)
 *   inside a meaningful series folder, which takes the folder name.
 * rankOut = 0 for numbered volumes, 1 for extras. */
static bool autoParseSeries(const char *title, const char *path, char *keyOut,
                            size_t keyCap, int *volumeOut, int *rankOut)
{
    if (volumeOut)
        *volumeOut = -1;
    if (rankOut)
        *rankOut = 1;
    if (!keyOut || keyCap == 0)
        return false;
    keyOut[0] = 0;
    if (!title)
        title = "";

    uint32_t cps[AUTO_MAX_CP];
    int n = 0;
    for (const char *s = title; *s && n < AUTO_MAX_CP;) {
        uint32_t cp;
        int len = docUtf8Decode(s, &cp);
        if (len <= 0)
            len = 1;
        cps[n++] = cp;
        s += len;
    }
    if (n == 0) {
        autoParentKey(path, keyOut, keyCap);
        return false;
    }

    int vol = -1;
    int tokCp = autoFindVolumeToken(cps, n, &vol);
    bool hasVol = (tokCp >= 0);
    if (!hasVol) {
        tokCp = autoFindTailVolume(cps, n, &vol);
        hasVol = (tokCp >= 0);
    }

    if (hasVol) {
        int rank = 0;
        const int keyEnd = autoTrimEndCp(cps, tokCp);
        if (keyEnd > 0) {
            autoCopyCps(title, 0, keyEnd, keyOut, keyCap);
            if (autoIsExtraTitle(keyOut))
                rank = 1; /* 番外/短篇 even when numbered: keep it after the volumes */
        }
        if (!keyOut[0]) {
            if (!autoParentKey(path, keyOut, keyCap)) {
                int endCp = autoTrimEndCp(cps, n);
                int startCp = 0;
                while (startCp < endCp && isTitleSpaceCp(cps[startCp]))
                    startCp++;
                autoCopyCps(title, startCp, endCp, keyOut, keyCap);
            }
        }
        if (volumeOut)
            *volumeOut = vol;
        if (rankOut)
            *rankOut = rank;
        return true;
    }

    /* No volume: full title is the key, suffix-only words take the folder. */
    int endCp = autoTrimEndCp(cps, n);
    int startCp = 0;
    while (startCp < endCp && isTitleSpaceCp(cps[startCp]))
        startCp++;
    const int cpCount = endCp - startCp;
    if (cpCount > 0)
        autoCopyCps(title, startCp, endCp, keyOut, keyCap);
    if (cpCount > 0 && cpCount <= 8 && autoIsExtraTitle(keyOut)) {
        char parent[BOOK_TITLE_MAX];
        if (autoParentKey(path, parent, sizeof(parent)))
            copyTrunc(keyOut, keyCap, parent);
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* libNaturalCompare                                                         */
/* ------------------------------------------------------------------------- */
/* Codepoint walk; when both sides are at a numeral run (ASCII/fullwidth digits
 * or Chinese numerals) the runs are compared as numbers, with the shorter raw
 * run (fewer leading zeros) first on a value tie. */
int libNaturalCompare(const char *a, const char *b)
{
    if (a == b)
        return 0;
    if (!a)
        return (b && b[0]) ? -1 : 0;
    if (!b)
        return a[0] ? 1 : 0;
    const char *pa = a;
    const char *pb = b;
    while (*pa && *pb) {
        uint32_t ca = 0, cb = 0;
        int la = docUtf8Decode(pa, &ca);
        int lb = docUtf8Decode(pb, &cb);
        if (la <= 0)
            la = 1;
        if (lb <= 0)
            lb = 1;
        if (autoIsNumeral(ca) && autoIsNumeral(cb)) {
            uint64_t va = 0, vb = 0;
            int ra = 0, rb = 0;
            const int ba = autoNumeralRunBytes(pa, &va, &ra);
            const int bb = autoNumeralRunBytes(pb, &vb, &rb);
            if (va != vb)
                return va < vb ? -1 : 1;
            if (ra != rb)
                return ra < rb ? -1 : 1;
            pa += ba;
            pb += bb;
            continue;
        }
        if (ca != cb)
            return ca < cb ? -1 : 1;
        pa += la;
        pb += lb;
    }
    if (*pa)
        return 1;
    if (*pb)
        return -1;
    return 0;
}

/* first non-empty line of a TXT (decoded from a 4 KiB sample), 2..40 glyphs */
static void txtTitleFromFile(const char *path, char *out, size_t cap)
{
    baseNoExt(path, out, cap);
    size_t len = 0;
    uint8_t *data = docReadFileHead(path, 4096, &len);
    if (!data || len == 0) {
        free(data);
        return;
    }
    int enc = docDetectEncoding(data, len);
    size_t ulen = 0;
    char *utf = docBytesToUtf8(data, len, enc, 16384, &ulen);
    free(data);
    if (!utf)
        return;

    size_t i = 0;
    while (i < ulen) {
        size_t lineStart = i;
        while (i < ulen && utf[i] != '\n' && utf[i] != '\r')
            i++;
        size_t lineEnd = i;
        trimTitleRange(utf, &lineStart, &lineEnd);
        if (lineEnd > lineStart) {
            int cps = 0;
            for (size_t k = lineStart; k < lineEnd;) {
                uint32_t cp;
                int n = docUtf8Decode(utf + k, &cp);
                if (n <= 0)
                    n = 1;
                k += (size_t)n;
                cps++;
            }
            if (cps >= 2 && cps <= 40) {
                char tmp[BOOK_TITLE_MAX];
                size_t n = lineEnd - lineStart;
                if (n > sizeof(tmp) - 1)
                    n = sizeof(tmp) - 1;
                memcpy(tmp, utf + lineStart, n);
                tmp[n] = 0;
                copyTrunc(out, cap, tmp);
            }
            break;
        }
        while (i < ulen && (utf[i] == '\n' || utf[i] == '\r'))
            i++;
    }
    free(utf);
}

static bool zipHasImages(const char *path)
{
    ZipZip *z = zipOpen(path);
    if (!z)
        return false;
    bool found = false;
    for (int i = 0; i < zipCount(z); i++) {
        const char *name = zipName(z, i);
        if (name && docIsImageName(name)) {
            size_t n = strlen(name);
            if (n > 0 && name[n - 1] != '/') {
                found = true;
                break;
            }
        }
    }
    zipClose(z);
    return found;
}

/* ------------------------------------------------------------------------- */
/* scan context                                                             */
/* ------------------------------------------------------------------------- */

typedef struct {
    Library       *lib;
    ScanProgressFn fn;
    void          *user;
    ScanProgress   progress;
    bool           cancelled;
    bool           peek_bare_epub;  /* v1.4: peek EPUBs named just "1"/"第1卷" */
} ScanCtx;

static void scanReport(ScanCtx *c)
{
    if (!c->fn || c->cancelled)
        return;
    if (!c->fn(&c->progress, c->user))
        c->cancelled = true;
}

static void addBook(ScanCtx *c, BookMeta *meta)
{
    if (c->lib->count >= BOOK_MAX_BOOKS)
        return;
    for (int i = 0; i < c->lib->count; i++) {
        if (strcmp(c->lib->items[i].path, meta->path) == 0)
            return; /* duplicate path */
    }
    if (!meta->title[0])
        baseNoExt(meta->path, meta->title, sizeof(meta->title));
    c->lib->items[c->lib->count++] = *meta;
    c->progress.books_found = c->lib->count;
    scanReport(c);
}

static void scanDir(ScanCtx *c, const char *path, int depth, bool recurse)
{
    if (c->cancelled)
        return;
    DIR *dir = opendir(path);
    if (!dir)
        return;
    char full[BOOK_PATH_MAX];
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (c->cancelled)
            break;
        const char *name = ent->d_name;
        if (!name[0] || name[0] == '.')
            continue;
        int n = snprintf(full, sizeof(full), "%s/%s", path, name);
        if (n < 0 || (size_t)n >= sizeof(full))
            continue;
        struct stat st;
        if (stat(full, &st) != 0)
            continue;
        c->progress.files_seen++;
        copyTrunc(c->progress.current, sizeof(c->progress.current), full);

        if (S_ISDIR(st.st_mode)) {
            if (isSystemName(name))
                continue;
            if (docCountImagesInDir(full) >= 3) {
                BookMeta meta;
                metaFromPath(&meta, full, BOOK_IMAGES, (uint64_t)st.st_size);
                addBook(c, &meta);
            } else if (recurse && depth < SCAN_MAX_DEPTH) {
                scanDir(c, full, depth + 1, true);
            }
        } else if (S_ISREG(st.st_mode)) {
            BookMeta meta;
            if (docHasExt(name, "epub")) {
                metaFromPath(&meta, full, BOOK_EPUB, (uint64_t)st.st_size);
                if (docEpubPeekMeta(full, &meta)) {
                    if (!meta.title[0])
                        baseNoExt(full, meta.title, sizeof(meta.title));
                }
                addBook(c, &meta);
            } else if (docHasExt(name, "txt")) {
                metaFromPath(&meta, full, BOOK_TXT, (uint64_t)st.st_size);
                txtTitleFromFile(full, meta.title, sizeof(meta.title));
                addBook(c, &meta);
            } else if (docHasExt(name, "mobi") || docHasExt(name, "prc") ||
                       docHasExt(name, "azw")) {
                metaFromPath(&meta, full, BOOK_MOBI, (uint64_t)st.st_size);
                if (docMobiPeekMeta(full, &meta)) {
                    if (!meta.title[0])
                        baseNoExt(full, meta.title, sizeof(meta.title));
                }
                addBook(c, &meta);
            } else if (docHasExt(name, "cbz")) {
                metaFromPath(&meta, full, BOOK_IMAGES, (uint64_t)st.st_size);
                addBook(c, &meta);
            } else if (docHasExt(name, "zip")) {
                if (zipHasImages(full)) {
                    metaFromPath(&meta, full, BOOK_IMAGES,
                                 (uint64_t)st.st_size);
                    addBook(c, &meta);
                }
            }
        }
        if ((c->progress.files_seen % SCAN_CB_EVERY) == 0)
            scanReport(c);
    }
    closedir(dir);
}

bool libScan(Library *lib, ScanProgressFn fn, void *user)
{
    if (!lib)
        return false;
    lib->count = 0;
    ScanCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.lib = lib;
    ctx.fn = fn;
    ctx.user = user;

    u64 started = svcGetSystemTick();
    for (size_t i = 0; i < sizeof(kScanRoots) / sizeof(kScanRoots[0]); i++) {
        if (ctx.cancelled)
            break;
        DIR *d = opendir(kScanRoots[i]);
        if (!d)
            continue; /* root does not exist */
        closedir(d);
        scanDir(&ctx, kScanRoots[i], 1, true);
    }
    libSort(lib);
    uint32_t elapsedMs = (uint32_t)((svcGetSystemTick() - started) /
                                    (SYSCLOCK_ARM11 / 1000));
    printf("[scan] %d entries seen, %d books, %u ms\n", ctx.progress.files_seen,
           lib->count, (unsigned)elapsedMs);
    return !ctx.cancelled;
}

/* ------------------------------------------------------------------------- */
/* sorting                                                                  */
/* ------------------------------------------------------------------------- */

static int compareBooks(const void *pa, const void *pb)
{
    const BookMeta *a = (const BookMeta *)pa;
    const BookMeta *b = (const BookMeta *)pb;
    int cmp = libNaturalCompare(a->title, b->title); /* numeric-aware */
    if (cmp != 0)
        return cmp;
    return strcmp(a->path, b->path);
}

void libSort(Library *lib)
{
    if (lib && lib->count > 1)
        qsort(lib->items, (size_t)lib->count, sizeof(BookMeta), compareBooks);
}

/* ------------------------------------------------------------------------- */
/* library categories (v1.2)                                                 */
/* ------------------------------------------------------------------------- */

#define CAT_SINGLES_KEY "@@single@@"
#define CAT_OTHER_KEY   "@@other@@"

static bool hasBookExt(const char *name)
{
    return docHasExt(name, "epub") || docHasExt(name, "txt") ||
           docHasExt(name, "cbz") || docHasExt(name, "zip") ||
           docHasExt(name, "mobi") || docHasExt(name, "prc") ||
           docHasExt(name, "azw");
}

static int compareCategories(const void *pa, const void *pb)
{
    const BookCategory *a = (const BookCategory *)pa;
    const BookCategory *b = (const BookCategory *)pb;
    if (a->is_all != b->is_all)
        return a->is_all ? 1 : -1;
    return strcmp(a->name, b->name);
}

/* --- category discovery (v1.3) -------------------------------------------
 * Every directory that DIRECTLY contains books becomes a category, discovered
 * by walking the roots (depth limited). This matches real SD layouts like
 *   /books/Reader/                     -> category "Reader"        (1 book)
 *   /books/Reader/魔女之旅/            -> category "Reader/魔女之旅" (29 books)
 * and avoids parsing any book metadata, so the category list appears at once. */
typedef struct {
    CategoryList *cats;
    bool          any_sub;   /* saw at least one non-root category */
} CatCtx;

static void catAdd(CategoryList *cats, const char *name, const char *key,
                   int count, bool direct_only, bool is_all)
{
    if (!cats || cats->count >= BOOK_MAX_CATEGORIES)
        return;
    BookCategory *c = &cats->items[cats->count++];
    memset(c, 0, sizeof(*c));
    copyTrunc(c->name, sizeof(c->name),
              (name && name[0]) ? name : "未命名分类");
    snprintf(c->key, sizeof(c->key), "%s", key ? key : "");
    c->count = count;
    c->root_only = direct_only ? 1 : 0;
    c->is_all = is_all ? 1 : 0;
}

/* count direct book files / image-book dirs in one directory; also report
 * whether it has sub-directories worth recursing into */
static int catDirBooks(const char *path, bool *out_has_subdirs)
{
    if (out_has_subdirs) *out_has_subdirs = false;
    DIR *d = opendir(path);
    if (!d)
        return 0;
    int books = 0;
    char full[BOOK_PATH_MAX];
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *name = ent->d_name;
        if (!name[0] || name[0] == '.')
            continue;
        int n = snprintf(full, sizeof(full), "%s/%s", path, name);
        if (n < 0 || (size_t)n >= sizeof(full))
            continue;
        struct stat st;
        if (stat(full, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (isSystemName(name))
                continue;
            if (docCountImagesInDir(full) >= 3) {
                books++;      /* image folder = one book */
                continue;
            }
            if (out_has_subdirs) *out_has_subdirs = true;
        } else if (S_ISREG(st.st_mode) && hasBookExt(name)) {
            books++;
        }
    }
    closedir(d);
    return books;
}

static void catWalk(CatCtx *c, const char *root, const char *path, int depth)
{
    if (c->cats->count >= BOOK_MAX_CATEGORIES - 2)
        return;
    bool has_subdirs = false;
    const int books = catDirBooks(path, &has_subdirs);
    const bool root_level = (strcmp(path, root) == 0);
    if (books > 0) {
        char label[BOOK_TITLE_MAX];
        if (root_level) {
            snprintf(label, sizeof(label), "%s（根目录）", docPathBase(root));
        } else {
            const char *rel = path + strlen(root);
            if (*rel == '/')
                rel++;
            copyTrunc(label, sizeof(label), rel);
        }
        catAdd(c->cats, label, path, books, true, false);
        if (!root_level)
            c->any_sub = true;
    }
    if (!has_subdirs || depth >= 4)
        return;
    /* second pass: recurse into the sub-directories */
    DIR *d = opendir(path);
    if (!d)
        return;
    char full[BOOK_PATH_MAX];
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *name = ent->d_name;
        if (!name[0] || name[0] == '.')
            continue;
        int n = snprintf(full, sizeof(full), "%s/%s", path, name);
        if (n < 0 || (size_t)n >= sizeof(full))
            continue;
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISDIR(st.st_mode))
            continue;
        if (isSystemName(name))
            continue;
        if (docCountImagesInDir(full) >= 3)
            continue;                          /* image book, not a category */
        catWalk(c, root, full, depth + 1);
        if (c->cats->count >= BOOK_MAX_CATEGORIES - 2)
            break;
    }
    closedir(d);
}

bool libScanCategories(CategoryList *cats, ScanProgressFn fn, void *user)
{
    (void)fn;
    (void)user;
    if (!cats)
        return false;
    cats->count = 0;
    CatCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.cats = cats;
    for (size_t r = 0; r < sizeof(kScanRoots) / sizeof(kScanRoots[0]); r++) {
        DIR *d = opendir(kScanRoots[r]);
        const char *root = kScanRoots[r];
        if (!d)
            continue;
        closedir(d);
        catWalk(&ctx, root, root, 0);
    }
    if (!ctx.any_sub) {
        /* flat SD layout: keep the v1.0 single-level shelf */
        cats->count = 0;
        return true;
    }
    catAdd(cats, "全部书籍", "", -1, false, true);
    qsort(cats->items, (size_t)cats->count, sizeof(BookCategory),
          compareCategories);
    return true;
}

/* Fill lib with the books of one folder-mode category (full metadata parse). */
bool libScanCategory(Library *lib, const BookCategory *cat,
                     ScanProgressFn fn, void *user)
{
    if (!lib || !cat)
        return false;
    lib->count = 0;
    if (cat->is_all)
        return libScan(lib, fn, user);
    ScanCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.lib = lib;
    ctx.fn = fn;
    ctx.user = user;
    u64 started = svcGetSystemTick();
    if (cat->key[0]) {
        if (cat->root_only)
            scanDir(&ctx, cat->key, 1, false);
        else
            scanDir(&ctx, cat->key, 1, true);
    }
    libSort(lib);
    uint32_t elapsedMs = (uint32_t)((svcGetSystemTick() - started) /
                                    (SYSCLOCK_ARM11 / 1000));
    printf("[scan] category '%s': %d books, %u ms\n", cat->name, lib->count,
           (unsigned)elapsedMs);
    return !ctx.cancelled;
}

/* --- fast category scan (v1.3) ------------------------------------------
 * Only file names / sizes / extensions are used, so entering a folder with
 * dozens of EPUBs stays instant on the old 3DS. Metadata is refined lazily
 * by libPeekBookMeta() when the user selects a book. */
static void fastAddFile(ScanCtx *c, const char *full, const char *name,
                        uint64_t size)
{
    BookMeta meta;
    memset(&meta, 0, sizeof(meta));
    snprintf(meta.path, sizeof(meta.path), "%s", full);
    meta.file_size = size;
    meta.volume = -1;
    meta.vol_rank = 1;
    meta.cat_id = 0xFFFF;
    if (docHasExt(name, "epub"))
        meta.kind = BOOK_EPUB;
    else if (docHasExt(name, "txt"))
        meta.kind = BOOK_TXT;
    else if (docHasExt(name, "cbz") || docHasExt(name, "zip"))
        meta.kind = BOOK_IMAGES;
    else if (docHasExt(name, "mobi") || docHasExt(name, "prc") ||
             docHasExt(name, "azw"))
        meta.kind = BOOK_MOBI;
    else
        return;
    baseNoExt(full, meta.title, sizeof(meta.title));
    if (!meta.title[0])
        copyTrunc(meta.title, sizeof(meta.title), docPathBase(full));

    /* v1.4: a file name that is only a volume token carries no series name
     * ("1.epub": 28 bytes, "24.epub", "第1卷.epub"). Peek the book metadata so
     * the real series title is available for the auto classification. MOBI
     * metadata (PalmDB table + record 0 + EXTH) is equally cheap. */
    if (c->peek_bare_epub && meta.title[0] &&
        autoBareVolumeTitle(meta.title) &&
        (meta.kind == BOOK_EPUB || meta.kind == BOOK_MOBI)) {
        bool peeked = (meta.kind == BOOK_EPUB)
                          ? docEpubPeekMeta(full, &meta)
                          : docMobiPeekMeta(full, &meta);
        if (!peeked || !meta.title[0])
            baseNoExt(full, meta.title, sizeof(meta.title));
    }
    addBook(c, &meta);
}

static void fastScanDir(ScanCtx *c, const char *path, int depth, bool recurse)
{
    if (c->cancelled)
        return;
    DIR *dir = opendir(path);
    if (!dir)
        return;
    char full[BOOK_PATH_MAX];
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (c->cancelled)
            break;
        const char *name = ent->d_name;
        if (!name[0] || name[0] == '.')
            continue;
        int n = snprintf(full, sizeof(full), "%s/%s", path, name);
        if (n < 0 || (size_t)n >= sizeof(full))
            continue;
        struct stat st;
        if (stat(full, &st) != 0)
            continue;
        c->progress.files_seen++;
        copyTrunc(c->progress.current, sizeof(c->progress.current), full);
        if (S_ISDIR(st.st_mode)) {
            if (isSystemName(name))
                continue;
            if (docCountImagesInDir(full) >= 3) {
                BookMeta meta;
                metaFromPath(&meta, full, BOOK_IMAGES, (uint64_t)st.st_size);
                addBook(c, &meta);
            } else if (recurse && depth < SCAN_MAX_DEPTH) {
                fastScanDir(c, full, depth + 1, true);
            }
        } else if (S_ISREG(st.st_mode)) {
            fastAddFile(c, full, name, (uint64_t)st.st_size);
        }
        if ((c->progress.files_seen & 7) == 0)
            scanReport(c);
    }
    closedir(dir);
}

bool libScanCategoryFast(Library *lib, const BookCategory *cat,
                         ScanProgressFn fn, void *user)
{
    if (!lib || !cat)
        return false;
    lib->count = 0;
    ScanCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.lib = lib;
    ctx.fn = fn;
    ctx.user = user;
    u64 started = svcGetSystemTick();
    if (cat->is_all) {
        for (size_t i = 0; i < sizeof(kScanRoots) / sizeof(kScanRoots[0]); i++) {
            if (ctx.cancelled)
                break;
            DIR *d = opendir(kScanRoots[i]);
            if (!d)
                continue;
            closedir(d);
            fastScanDir(&ctx, kScanRoots[i], 1, true);
        }
    } else if (cat->key[0]) {
        fastScanDir(&ctx, cat->key, 1, !cat->root_only);
    }
    libSort(lib);
    uint32_t elapsedMs = (uint32_t)((svcGetSystemTick() - started) /
                                    (SYSCLOCK_ARM11 / 1000));
    printf("[scan] fast category '%s': %d books, %u ms\n", cat->name, lib->count,
           (unsigned)elapsedMs);
    return !ctx.cancelled;
}

/* v1.4: fast scan of EVERY root into the caller's library (auto mode source).
 * Only directory entries are read; EPUB metadata is peeked only for bare volume
 * file names (see fastAddFile). No cache file is read or written. */
bool libScanFastAll(Library *lib, ScanProgressFn fn, void *user)
{
    if (!lib)
        return false;
    lib->count = 0;
    ScanCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.lib = lib;
    ctx.fn = fn;
    ctx.user = user;
    ctx.peek_bare_epub = true;
    u64 started = svcGetSystemTick();
    for (size_t i = 0; i < sizeof(kScanRoots) / sizeof(kScanRoots[0]); i++) {
        if (ctx.cancelled)
            break;
        DIR *d = opendir(kScanRoots[i]);
        if (!d)
            continue; /* root does not exist */
        closedir(d);
        fastScanDir(&ctx, kScanRoots[i], 1, true);
    }
    libSort(lib);
    uint32_t elapsedMs = (uint32_t)((svcGetSystemTick() - started) /
                                    (SYSCLOCK_ARM11 / 1000));
    printf("[scan] fast all: %d entries seen, %d books, %u ms\n",
           ctx.progress.files_seen, lib->count, (unsigned)elapsedMs);
    return !ctx.cancelled;
}

/* Lazily refine a fast-scanned entry: EPUB metadata / TXT first line. */
bool libPeekBookMeta(BookMeta *meta)
{
    if (!meta || !meta->path[0])
        return false;
    bool changed = false;
    if (meta->kind == BOOK_EPUB) {
        BookMeta tmp;
        memset(&tmp, 0, sizeof(tmp));
        if (docEpubPeekMeta(meta->path, &tmp)) {
            if (tmp.title[0] && strcmp(tmp.title, meta->title) != 0) {
                copyTrunc(meta->title, sizeof(meta->title), tmp.title);
                changed = true;
            }
            if (tmp.author[0] && strcmp(tmp.author, meta->author) != 0) {
                copyTrunc(meta->author, sizeof(meta->author), tmp.author);
                changed = true;
            }
        }
    } else if (meta->kind == BOOK_TXT) {
        char title[BOOK_TITLE_MAX];
        txtTitleFromFile(meta->path, title, sizeof(title));
        if (title[0] && strcmp(title, meta->title) != 0) {
            copyTrunc(meta->title, sizeof(meta->title), title);
            changed = true;
        }
    } else if (meta->kind == BOOK_MOBI) {
        BookMeta tmp;
        memset(&tmp, 0, sizeof(tmp));
        if (docMobiPeekMeta(meta->path, &tmp)) {
            if (tmp.title[0] && strcmp(tmp.title, meta->title) != 0) {
                copyTrunc(meta->title, sizeof(meta->title), tmp.title);
                changed = true;
            }
            if (tmp.author[0] && strcmp(tmp.author, meta->author) != 0) {
                copyTrunc(meta->author, sizeof(meta->author), tmp.author);
                changed = true;
            }
        }
    }
    return changed;
}

/* ---------------- title-mode grouping ---------------- */
static bool keyIsDigit(uint32_t cp)
{
    return (cp >= '0' && cp <= '9') || (cp >= 0xFF10 && cp <= 0xFF19);
}

static bool keyIsSep(uint32_t cp)
{
    return cp == '_' || cp == '-' || cp == '.' || cp == 0x00B7 ||
           cp == 0x2022 || cp == 0x2014 || cp == 0x2013 || cp == 0x3010 ||
           cp == 0xFF5E || cp == '~' || cp == '#';
}

void libTitleKey(const char *title, char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    out[0] = 0;
    if (!title || !title[0])
        return;
    enum { KEY_MAX_CP = 160 };
    uint32_t cps[KEY_MAX_CP];
    int n = 0;
    const char *s = title;
    while (*s && n < KEY_MAX_CP) {
        uint32_t cp = 0;
        int len = docUtf8Decode(s, &cp);
        if (len <= 0)
            len = 1;
        cps[n++] = cp;
        s += len;
    }
    int end = n;
    for (int guard = 0; guard < 12; guard++) {
        const int before = end;
        /* trailing spaces / separators */
        while (end > 0 && (isTitleSpaceCp(cps[end - 1]) || keyIsSep(cps[end - 1])))
            end--;
        /* trailing digit run = volume number */
        int e = end;
        while (e > 0 && keyIsDigit(cps[e - 1]))
            e--;
        if (e < end && e > 0)
            end = e;
        /* trailing volume suffix: 卷 / 册 / 集 / 部 / 篇 / 章 / 回 / 话 */
        if (end > 0) {
            const uint32_t last = cps[end - 1];
            if (last == 0x5377 || last == 0x518C || last == 0x96C6 ||
                last == 0x90E8 || last == 0x7BC7 || last == 0x7AE0 ||
                last == 0x56DE || last == 0x8BDD) {
                end--;
                while (end > 0 && keyIsDigit(cps[end - 1]))
                    end--;
                if (end > 0 && cps[end - 1] == 0x7B2C) /* 第 */
                    end--;
            }
        }
        /* trailing bracketed number: （1） (2) 【3】 */
        const uint32_t close = end > 0 ? cps[end - 1] : 0;
        if (close == 0xFF09 || close == ')' || close == 0x3011) {
            const uint32_t open = (close == 0xFF09) ? 0xFF08
                               : (close == ')')     ? '('
                                                    : 0x3010;
            int i = end - 2;
            while (i >= 0 && (keyIsDigit(cps[i]) || isTitleSpaceCp(cps[i]) ||
                              cps[i] == '.' || cps[i] == '#' || cps[i] == 0x7B2C))
                i--;
            if (i >= 0 && cps[i] == open)
                end = i;
        }
        if (end == before)
            break;
    }
    if (end <= 0) {
        snprintf(out, cap, "%s", title);
        return;
    }
    size_t o = 0;
    for (int i = 0; i < end; i++) {
        char b[4];
        int l = docUtf8Encode(cps[i], b);
        if (l <= 0)
            continue;
        if (o + (size_t)l > cap - 1)
            break;
        memcpy(out + o, b, (size_t)l);
        o += (size_t)l;
    }
    out[o] = 0;
    if (!out[0])
        snprintf(out, cap, "%s", title);
}

static int catFindByKey(const CategoryList *cats, const char *key)
{
    if (!cats || !key)
        return -1;
    for (int i = 0; i < cats->count; i++) {
        const BookCategory *c = &cats->items[i];
        if (c->is_all || !strcmp(c->key, CAT_SINGLES_KEY) ||
            !strcmp(c->key, CAT_OTHER_KEY))
            continue;
        if (!strcmp(c->key, key))
            return i;
    }
    return -1;
}

void libBuildTitleCategories(const Library *all, CategoryList *cats)
{
    if (!cats)
        return;
    cats->count = 0;
    if (!all)
        return;
    int overflow = 0;
    for (int i = 0; i < all->count; i++) {
        char key[BOOK_TITLE_MAX];
        libTitleKey(all->items[i].title, key, sizeof(key));
        if (!key[0])
            snprintf(key, sizeof(key), "%s", all->items[i].title);
        int idx = catFindByKey(cats, key);
        if (idx >= 0) {
            cats->items[idx].count++;
            continue;
        }
        if (cats->count < BOOK_MAX_CATEGORIES - 3) {
            catAdd(cats, key, key, 1, false, false);
        } else {
            overflow++;
        }
    }
    /* keep groups with >=2 books, merge single books into one category */
    int singles = 0;
    int kept = 0;
    for (int i = 0; i < cats->count; i++) {
        if (cats->items[i].count >= 2) {
            if (kept != i)
                cats->items[kept] = cats->items[i];
            kept++;
        } else {
            singles += cats->items[i].count;
        }
    }
    cats->count = kept;
    if (singles > 0)
        catAdd(cats, "其它单本", CAT_SINGLES_KEY, singles, false, false);
    if (overflow > 0)
        catAdd(cats, "其它书籍", CAT_OTHER_KEY, overflow, false, false);
    catAdd(cats, "全部书籍", "", all->count, false, true);
    qsort(cats->items, (size_t)cats->count, sizeof(BookCategory),
          compareCategories);
}

static int titleKeyCount(const Library *all, const char *key)
{
    int c = 0;
    for (int i = 0; i < all->count; i++) {
        char k[BOOK_TITLE_MAX];
        libTitleKey(all->items[i].title, k, sizeof(k));
        if (!k[0])
            snprintf(k, sizeof(k), "%s", all->items[i].title);
        if (!strcmp(k, key))
            c++;
    }
    return c;
}

static bool titleKeyIsGrouped(const CategoryList *cats, const char *key)
{
    for (int i = 0; i < cats->count; i++) {
        const BookCategory *c = &cats->items[i];
        if (c->is_all || !strcmp(c->key, CAT_SINGLES_KEY) ||
            !strcmp(c->key, CAT_OTHER_KEY))
            continue;
        if (!strcmp(c->key, key))
            return true;
    }
    return false;
}

void libTitleCategoryBooks(Library *dst, const Library *all,
                           const CategoryList *cats, const BookCategory *cat)
{
    if (!dst)
        return;
    dst->count = 0;
    if (!all || !cat)
        return;
    for (int i = 0; i < all->count && dst->count < BOOK_MAX_BOOKS; i++) {
        const BookMeta *m = &all->items[i];
        bool take = false;
        if (cat->is_all) {
            take = true;
        } else {
            char key[BOOK_TITLE_MAX];
            libTitleKey(m->title, key, sizeof(key));
            if (!key[0])
                snprintf(key, sizeof(key), "%s", m->title);
            if (!strcmp(cat->key, CAT_SINGLES_KEY)) {
                take = titleKeyCount(all, key) <= 1;
            } else if (!strcmp(cat->key, CAT_OTHER_KEY)) {
                take = !titleKeyIsGrouped(cats, key) &&
                       titleKeyCount(all, key) >= 2;
            } else {
                take = !strcmp(key, cat->key);
            }
        }
        if (take)
            dst->items[dst->count++] = *m;
    }
    libSort(dst);
}

/* ------------------------------------------------------------------------- */
/* automatic series categories (v1.4)                                        */
/* ------------------------------------------------------------------------- */

#define AUTO_CATS_OVERHEAD 2   /* "其它单本" + "全部书籍" */

/* prefix merge: does a single key continue an existing series?
 * "魔女之旅 番外" vs "魔女之旅" -> true (separator after the base key) */
static bool autoKeyExtendsBase(const char *single, const char *base)
{
    const size_t blen = strlen(base);
    if (blen == 0 || strlen(single) <= blen)
        return false;
    if (memcmp(single, base, blen) != 0)
        return false;
    uint32_t cp;
    int len = docUtf8Decode(single + blen, &cp);
    if (len <= 0)
        return false;
    return cp == ' ' || cp == '-' || cp == '_' || cp == 0x00B7 ||
           cp == ':' || cp == 0xFF1A;
}

/* suffix merge: does "学园物语" name the tail of "魔女之旅 学园物语"? */
static bool autoKeyEndsWith(const char *base, const char *tail)
{
    const size_t blen = strlen(base);
    const size_t tlen = strlen(tail);
    if (blen <= tlen || docUtf8Count(tail) < 2)
        return false;
    if (memcmp(base + blen - tlen, tail, tlen) != 0)
        return false;
    const size_t idx = blen - tlen;
    size_t prev = idx - 1;
    while (prev > 0 && ((unsigned char)base[prev] & 0xC0) == 0x80)
        prev--;
    uint32_t cp;
    int len = docUtf8Decode(base + prev, &cp);
    if (len <= 0)
        return false;
    return cp == ' ' || cp == '-' || cp == '_' || cp == 0x00B7 ||
           cp == ':' || cp == 0xFF1A;
}

static int autoCompareBooks(const void *pa, const void *pb)
{
    const BookMeta *a = (const BookMeta *)pa;
    const BookMeta *b = (const BookMeta *)pb;
    if (a->vol_rank != b->vol_rank)
        return a->vol_rank ? 1 : -1;   /* numbered volumes before extras */
    if (a->volume != b->volume)
        return a->volume < b->volume ? -1 : 1;
    int cmp = libNaturalCompare(a->title, b->title);
    if (cmp != 0)
        return cmp;
    return strcmp(a->path, b->path);
}

static int autoCompareAllBooks(const void *pa, const void *pb)
{
    const BookMeta *a = (const BookMeta *)pa;
    const BookMeta *b = (const BookMeta *)pb;
    if (a->cat_id != b->cat_id)
        return a->cat_id < b->cat_id ? -1 : 1;
    return autoCompareBooks(pa, pb);
}

/* Group the whole library into virtual series folders:
 *   - one category per series with >= 2 books, sorted by natural name,
 *   - single-book spin-offs merged into the base series,
 *   - remaining single books in "其它单本",
 *   - "全部书籍" last.
 * Fills BookMeta.volume / vol_rank / cat_id on every book. */
void libBuildAutoCategories(Library *lib, CategoryList *cats)
{
    if (!cats)
        return;
    cats->count = 0;
    if (!lib || lib->count <= 0) {
        catAdd(cats, "全部书籍", "", 0, false, true);
        printf("[auto] books=%d cats=%d\n", lib ? lib->count : 0,
               cats->count);
        return;
    }

    const int cap = BOOK_MAX_BOOKS;
    char *keys = (char *)malloc((size_t)cap * BOOK_TITLE_MAX);
    int *scratch = (int *)malloc((size_t)cap * 4u * sizeof(int));
    if (!keys || !scratch) {
        free(keys);
        free(scratch);
        for (int i = 0; i < lib->count; i++)
            lib->items[i].cat_id = 0xFFFF;
        catAdd(cats, "全部书籍", "", lib->count, false, true);
        printf("[auto] books=%d cats=%d (out of memory)\n", lib->count,
               cats->count);
        return;
    }
    int *gof = scratch;              /* book  -> group id              */
    int *gcnt = scratch + cap;       /* group -> book count            */
    int *gref = scratch + cap * 2;   /* group -> representative book   */
    int *gorder = scratch + cap * 3; /* series groups in display order */

    int groups = 0;
    for (int i = 0; i < lib->count; i++) {
        BookMeta *m = &lib->items[i];
        char *key = keys + (size_t)i * BOOK_TITLE_MAX;
        int vol = -1, rank = 1;
        autoParseSeries(m->title, m->path, key, BOOK_TITLE_MAX, &vol, &rank);
        m->volume = (int16_t)vol;
        m->vol_rank = (uint8_t)rank;
        int g = -1;
        for (int k = 0; k < groups; k++) {
            if (strcmp(key, keys + (size_t)gref[k] * BOOK_TITLE_MAX) == 0) {
                g = k;
                break;
            }
        }
        if (g < 0) {
            g = groups++;
            gcnt[g] = 0;
            gref[g] = i;
        }
        gof[i] = g;
        gcnt[g]++;
    }

    /* merge single-book spin-offs into an existing series ("魔女之旅 番外"
     * -> "魔女之旅"), two prefix passes as the contract requires. */
    for (int pass = 0; pass < 2; pass++) {
        bool changed = false;
        for (int g = 0; g < groups; g++) {
            if (gcnt[g] != 1)
                continue;
            const char *single = keys + (size_t)gref[g] * BOOK_TITLE_MAX;
            for (int h = 0; h < groups; h++) {
                if (h == g || gcnt[h] < 2)
                    continue;
                const char *base = keys + (size_t)gref[h] * BOOK_TITLE_MAX;
                if (!autoKeyExtendsBase(single, base))
                    continue;
                gof[gref[g]] = h;
                gcnt[h]++;
                gcnt[g] = 0;
                changed = true;
                break;
            }
        }
        if (!changed)
            break;
    }
    /* Extra pass: a single key naming the tail of a series ("学园物语" inside
     * "魔女之旅 学园物语") joins that series. */
    for (int g = 0; g < groups; g++) {
        if (gcnt[g] != 1)
            continue;
        const char *single = keys + (size_t)gref[g] * BOOK_TITLE_MAX;
        for (int h = 0; h < groups; h++) {
            if (h == g || gcnt[h] < 2)
                continue;
            const char *base = keys + (size_t)gref[h] * BOOK_TITLE_MAX;
            if (!autoKeyEndsWith(base, single))
                continue;
            gof[gref[g]] = h;
            gcnt[h]++;
            gcnt[g] = 0;
            break;
        }
    }

    /* series groups in natural name order (insertion sort: <= 512 entries) */
    int series = 0;
    for (int g = 0; g < groups; g++) {
        if (gcnt[g] >= 2)
            gorder[series++] = g;
    }
    for (int i = 1; i < series; i++) {
        const int v = gorder[i];
        const char *kv = keys + (size_t)gref[v] * BOOK_TITLE_MAX;
        int j = i - 1;
        while (j >= 0) {
            const char *kj = keys + (size_t)gref[gorder[j]] * BOOK_TITLE_MAX;
            if (libNaturalCompare(kj, kv) <= 0)
                break;
            gorder[j + 1] = gorder[j];
            j--;
        }
        gorder[j + 1] = v;
    }
    const int maxSeries = BOOK_MAX_CATEGORIES - AUTO_CATS_OVERHEAD;
    if (series > maxSeries) {
        for (int k = maxSeries; k < series; k++)
            gcnt[gorder[k]] = 0;   /* overflow: books become singles */
        series = maxSeries;
    }

    int singles = 0;
    for (int i = 0; i < lib->count; i++) {
        const int g = gof[i];
        if (g < 0 || gcnt[g] < 2)
            singles++;
    }

    int singlesCat = -1;
    for (int k = 0; k < series; k++) {
        const int g = gorder[k];
        const char *key = keys + (size_t)gref[g] * BOOK_TITLE_MAX;
        const int catIdx = cats->count;
        catAdd(cats, key, key, gcnt[g], false, false);
        if (cats->count == catIdx) {
            gcnt[g] = 0;   /* should not happen (series is capped above) */
            continue;
        }
        gref[g] = catIdx;  /* reuse: final category index */
    }
    if (singles > 0) {
        singlesCat = cats->count;
        catAdd(cats, "其它单本", CAT_SINGLES_KEY, singles, false, false);
        if (cats->count == singlesCat)
            singlesCat = -1;
    }
    catAdd(cats, "全部书籍", "", lib->count, false, true);

    for (int i = 0; i < lib->count; i++) {
        const int g = gof[i];
        uint16_t cid = 0xFFFF;
        if (g >= 0 && gcnt[g] >= 2)
            cid = (uint16_t)gref[g];
        else if (singlesCat >= 0)
            cid = (uint16_t)singlesCat;
        lib->items[i].cat_id = cid;
    }

    printf("[auto] books=%d cats=%d\n", lib->count, cats->count);
    for (int i = 0; i < cats->count; i++)
        printf("[auto] cat[%d] %s count=%d\n", i, cats->items[i].name,
               cats->items[i].count);
    free(keys);
    free(scratch);
}

/* Fill dst with the books of one auto-mode category and order them:
 * numbered volumes ascending first, then extras (volume, then natural title);
 * the "all" category additionally sorts by cat_id so series stay together. */
void libAutoCategoryBooks(Library *dst, const Library *all,
                          const CategoryList *cats, const BookCategory *cat)
{
    if (!dst)
        return;
    dst->count = 0;
    if (!all || !cat)
        return;
    const bool isAll = (cat->is_all != 0);
    int want = -1;
    if (!isAll) {
        if (!cats || cats->count <= 0)
            return;
        /* Normally cat points into cats->items, but callers may pass a copy
         * (the shelf copies the selected category), so fall back to the key. */
        for (int i = 0; i < cats->count; i++) {
            if (cat == &cats->items[i]) {
                want = i;
                break;
            }
        }
        if (want < 0) {
            for (int i = 0; i < cats->count; i++) {
                const BookCategory *c = &cats->items[i];
                if (!strcmp(c->key, cat->key) && c->is_all == cat->is_all) {
                    want = i;
                    break;
                }
            }
        }
        if (want < 0)
            return;
    }
    for (int i = 0; i < all->count && dst->count < BOOK_MAX_BOOKS; i++) {
        const BookMeta *m = &all->items[i];
        if (isAll || (int)m->cat_id == want)
            dst->items[dst->count++] = *m;
    }
    if (dst->count > 1)
        qsort(dst->items, (size_t)dst->count, sizeof(BookMeta),
              isAll ? autoCompareAllBooks : autoCompareBooks);
    if (dst->count > 0) {
        char list[768];
        size_t off = 0;
        const int shown = dst->count < 20 ? dst->count : 20;
        list[0] = 0;
        for (int i = 0; i < shown; i++) {
            int n = snprintf(list + off, sizeof(list) - off, "%s%s",
                             i ? " | " : "", dst->items[i].title);
            if (n < 0 || (size_t)n >= sizeof(list) - off)
                break;
            off += (size_t)n;
        }
        printf("[auto] list '%s' n=%d%s: %s\n", cat->name, dst->count,
               dst->count > shown ? " (first 20)" : "", list);
    }
}

/* ------------------------------------------------------------------------- */
/* library.txt cache                                                        */
/* ------------------------------------------------------------------------- */

static bool appendEscaped(DocBuf *b, const char *s)
{
    if (!s)
        return true;
    for (; *s; s++) {
        switch (*s) {
        case '\t':
            if (!docBufAppend(b, "\\t", 2))
                return false;
            break;
        case '\n':
            if (!docBufAppend(b, "\\n", 2))
                return false;
            break;
        case '\r':
            if (!docBufAppend(b, "\\r", 2))
                return false;
            break;
        case '\\':
            if (!docBufAppend(b, "\\\\", 2))
                return false;
            break;
        default:
            if (!docBufAppendChar(b, *s))
                return false;
            break;
        }
    }
    return true;
}

static void unescapeInPlace(char *s)
{
    char *w = s;
    for (char *r = s; *r;) {
        if (*r == '\\' && r[1]) {
            r++;
            switch (*r) {
            case 't':
                *w++ = '\t';
                break;
            case 'n':
                *w++ = '\n';
                break;
            case 'r':
                *w++ = '\r';
                break;
            default:
                *w++ = *r;
                break;
            }
            r++;
        } else {
            *w++ = *r++;
        }
    }
    *w = 0;
}

/* split s in place on '\t' into at most max fields; returns field count */
static int splitFields(char *s, char **fields, int max)
{
    int n = 0;
    char *p = s;
    while (n < max) {
        fields[n++] = p;
        char *tab = strchr(p, '\t');
        if (!tab)
            break;
        *tab = 0;
        p = tab + 1;
    }
    return n;
}

static bool parseIntField(const char *s, long *out)
{
    if (!s || !*s)
        return false;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (!end || *end)
        return false;
    *out = v;
    return true;
}

static bool parseU64Field(const char *s, uint64_t *out)
{
    if (!s || !*s)
        return false;
    uint64_t v = 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9')
            return false;
        v = v * 10 + (uint64_t)(*p - '0');
    }
    *out = v;
    return true;
}

bool libSave(const Library *lib)
{
    if (!lib)
        return false;
    DocBuf b;
    if (!docBufInit(&b, 4096, LIB_CACHE_CAP))
        return false;
    bool ok = docBufAppend(&b, LIB_HEADER "\n", sizeof(LIB_HEADER));
    for (int i = 0; ok && i < lib->count; i++) {
        const BookMeta *m = &lib->items[i];
        ok = appendEscaped(&b, m->title) && docBufAppendChar(&b, '\t') &&
             appendEscaped(&b, m->author) && docBufAppendChar(&b, '\t') &&
             appendEscaped(&b, m->path) && docBufAppendChar(&b, '\t');
        char num[32];
        int n = snprintf(num, sizeof(num), "%d", (int)m->kind);
        ok = ok && docBufAppend(&b, num, (size_t)n) &&
             docBufAppendChar(&b, '\t');
        n = snprintf(num, sizeof(num), "%llu",
                     (unsigned long long)m->file_size);
        ok = ok && docBufAppend(&b, num, (size_t)n) &&
             docBufAppendChar(&b, '\n');
    }
    if (ok) {
        uint8_t nul = 0;
        ok = docWriteFileAtomic(LIB_CACHE_PATH, b.data, b.len);
        (void)nul;
    }
    docBufFree(&b);
    return ok;
}

bool libLoad(Library *lib)
{
    if (!lib)
        return false;
    lib->count = 0;
    size_t len = 0;
    uint8_t *data = docReadWholeFile(LIB_CACHE_PATH, &len, LIB_CACHE_CAP);
    if (!data)
        return false;
    char *p = (char *)data;
    char *end = p + len;
    char *lineEnd = (char *)memchr(p, '\n', (size_t)(end - p));
    if (!lineEnd) {
        free(data);
        return false;
    }
    size_t hdrLen = (size_t)(lineEnd - p);
    while (hdrLen > 0 && p[hdrLen - 1] == '\r')
        hdrLen--;
    if (hdrLen != strlen(LIB_HEADER) ||
        memcmp(p, LIB_HEADER, strlen(LIB_HEADER)) != 0) {
        free(data);
        return false;
    }
    bool ok = true;
    p = lineEnd + 1;
    while (p < end) {
        lineEnd = (char *)memchr(p, '\n', (size_t)(end - p));
        char *le = lineEnd ? lineEnd : end;
        *le = 0;
        if (le > p && le[-1] == '\r')
            le[-1] = 0;
        if (*p) {
            if (lib->count >= BOOK_MAX_BOOKS) {
                ok = false;
                break;
            }
            BookMeta *m = &lib->items[lib->count];
            char *fields[5];
            int nf = splitFields(p, fields, 5);
            if (nf != 5) {
                ok = false;
                break;
            }
            unescapeInPlace(fields[0]);
            unescapeInPlace(fields[1]);
            unescapeInPlace(fields[2]);
            long kind;
            uint64_t size;
            if (!parseIntField(fields[3], &kind) || kind < 0 ||
                kind > (long)BOOK_MOBI ||
                !parseU64Field(fields[4], &size) ||
                fields[2][0] == 0) {
                ok = false;
                break;
            }
            memset(m, 0, sizeof(*m));
            m->volume = -1;      /* v1.4 cache is backward compatible */
            m->vol_rank = 1;
            m->cat_id = 0xFFFF;
            copyTrunc(m->title, sizeof(m->title), fields[0]);
            copyTrunc(m->author, sizeof(m->author), fields[1]);
            copyTrunc(m->path, sizeof(m->path), fields[2]);
            if (!m->title[0])
                baseNoExt(m->path, m->title, sizeof(m->title));
            m->kind = (BookKind)kind;
            m->file_size = size;
            lib->count++;
        }
        p = le + 1;
    }
    free(data);
    if (!ok) {
        lib->count = 0;
        return false;
    }
    libSort(lib);
    return true;
}

/* ------------------------------------------------------------------------- */
/* progress.txt                                                             */
/* ------------------------------------------------------------------------- */

uint64_t bookPathHash(const char *path)
{
    uint64_t h = 14695981039346656037ull;
    if (path) {
        for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
            h ^= (uint64_t)*p;
            h *= 1099511628211ull;
        }
    }
    return h;
}

static bool parseHashPrefix(const char *s, uint64_t *out, const char **endp)
{
    uint64_t v = 0;
    int digits = 0;
    while (digits < 16 && isxdigit((unsigned char)*s)) {
        char c = *s;
        uint64_t d;
        if (c >= '0' && c <= '9')
            d = (uint64_t)(c - '0');
        else
            d = (uint64_t)(tolower((unsigned char)c) - 'a' + 10);
        v = (v << 4) | d;
        digits++;
        s++;
    }
    if (digits == 0)
        return false;
    *out = v;
    if (endp)
        *endp = s;
    return true;
}

static bool parseProgressLine(char *line, uint64_t *hash, int *page,
                              int *percent)
{
    uint64_t h;
    const char *p;
    if (!parseHashPrefix(line, &h, &p))
        return false;
    if (*p != '\t')
        return false;
    p++;
    if (*p < '0' || *p > '9')
        return false;
    int pg = 0;
    while (*p >= '0' && *p <= '9')
        pg = pg * 10 + (*p++ - '0');
    if (*p != '\t')
        return false;
    p++;
    if (*p < '0' || *p > '9')
        return false;
    int pc = 0;
    while (*p >= '0' && *p <= '9')
        pc = pc * 10 + (*p++ - '0');
    if (*p != 0)
        return false;
    *hash = h;
    *page = pg;
    *percent = pc;
    return true;
}

bool bookProgressLoad(const char *path, BookProgress *out)
{
    if (!path || !path[0] || !out)
        return false;
    uint64_t want = bookPathHash(path);
    size_t len = 0;
    uint8_t *data = docReadWholeFile(PROGRESS_PATH, &len, PROGRESS_CAP);
    if (!data)
        return false;
    bool found = false;
    char *p = (char *)data;
    char *end = p + len;
    while (p < end && !found) {
        char *lineEnd = (char *)memchr(p, '\n', (size_t)(end - p));
        char *le = lineEnd ? lineEnd : end;
        char saved = *le;
        *le = 0;
        uint64_t hash;
        int page, percent;
        if (parseProgressLine(p, &hash, &page, &percent) && hash == want) {
            out->page = page;
            out->percent = percent;
            found = true;
        }
        *le = saved;
        p = le + 1;
    }
    free(data);
    return found;
}

/* v1.4: reading progress for a whole shelf from ONE progress.txt read.
 * out_percent[i] = 0..100, or -1 when the book has no saved progress. */
void bookProgressBatch(const BookMeta *books, int count, int *out_percent)
{
    if (!out_percent)
        return;
    if (count < 0)
        count = 0;
    for (int i = 0; i < count; i++)
        out_percent[i] = -1;
    if (!books || count == 0)
        return;

    size_t len = 0;
    uint8_t *data = docReadWholeFile(PROGRESS_PATH, &len, PROGRESS_CAP);
    if (!data)
        return;

    enum { PROGRESS_ENTRIES_MAX = BOOK_MAX_BOOKS * 2 };
    typedef struct {
        uint64_t hash;
        int      percent;
    } ProgEntry;
    ProgEntry *entries = (ProgEntry *)malloc(sizeof(ProgEntry) *
                                             (size_t)PROGRESS_ENTRIES_MAX);
    if (!entries) {
        free(data);
        return;
    }
    int n = 0;
    char *p = (char *)data;
    char *end = p + len;
    while (p < end && n < PROGRESS_ENTRIES_MAX) {
        char *lineEnd = (char *)memchr(p, '\n', (size_t)(end - p));
        char *le = lineEnd ? lineEnd : end;
        const char saved = *le;
        *le = 0;
        uint64_t hash;
        int page, percent;
        if (parseProgressLine(p, &hash, &page, &percent)) {
            (void)page;
            entries[n].hash = hash;
            entries[n].percent = percent;
            n++;
        }
        *le = saved;
        p = le + 1;
    }
    free(data);
    if (!entries)
        return;

    for (int i = 0; i < count; i++) {
        const uint64_t want = bookPathHash(books[i].path);
        for (int k = 0; k < n; k++) {
            if (entries[k].hash == want) {
                out_percent[i] = entries[k].percent;
                break;
            }
        }
    }
    free(entries);
}

bool bookProgressSave(const char *path, const BookProgress *prog)
{
    if (!path || !path[0] || !prog)
        return false;
    uint64_t want = bookPathHash(path);
    DocBuf b;
    if (!docBufInit(&b, 1024, PROGRESS_CAP))
        return false;

    size_t len = 0;
    uint8_t *data = docReadWholeFile(PROGRESS_PATH, &len, PROGRESS_CAP);
    if (data) {
        char *p = (char *)data;
        char *end = p + len;
        while (p < end) {
            char *lineEnd = (char *)memchr(p, '\n', (size_t)(end - p));
            char *le = lineEnd ? lineEnd : end;
            size_t lineLen = (size_t)(le - p);
            uint64_t hash;
            const char *after;
            bool ours = lineLen > 0 && parseHashPrefix(p, &hash, &after) &&
                        hash == want;
            if (!ours && lineLen > 0) {
                if (!docBufAppend(&b, p, lineLen) || !docBufAppendChar(&b, '\n')) {
                    free(data);
                    docBufFree(&b);
                    return false;
                }
            }
            p = le + 1;
        }
        free(data);
    }

    int page = prog->page < 0 ? 0 : prog->page;
    int percent = prog->percent < 0 ? 0 : prog->percent;
    if (percent > 100)
        percent = 100;
    char line[64];
    int n = snprintf(line, sizeof(line), "%016llx\t%d\t%d\n",
                     (unsigned long long)want, page, percent);
    bool ok = n > 0 && docBufAppend(&b, line, (size_t)n);
    if (ok)
        ok = docWriteFileAtomic(PROGRESS_PATH, b.data, b.len);
    docBufFree(&b);
    return ok;
}

void bookProgressForget(const char *path)
{
    if (!path || !path[0])
        return;
    uint64_t want = bookPathHash(path);
    size_t len = 0;
    uint8_t *data = docReadWholeFile(PROGRESS_PATH, &len, PROGRESS_CAP);
    if (!data)
        return;
    DocBuf b;
    if (!docBufInit(&b, 1024, PROGRESS_CAP)) {
        free(data);
        return;
    }
    char *p = (char *)data;
    char *end = p + len;
    bool changed = false;
    while (p < end) {
        char *lineEnd = (char *)memchr(p, '\n', (size_t)(end - p));
        char *le = lineEnd ? lineEnd : end;
        size_t lineLen = (size_t)(le - p);
        uint64_t hash;
        const char *after;
        bool ours = lineLen > 0 && parseHashPrefix(p, &hash, &after) &&
                    hash == want;
        if (ours) {
            changed = true;
        } else if (lineLen > 0) {
            if (!docBufAppend(&b, p, lineLen) ||
                !docBufAppendChar(&b, '\n')) {
                free(data);
                docBufFree(&b);
                return;
            }
        }
        p = le + 1;
    }
    if (changed)
        docWriteFileAtomic(PROGRESS_PATH, b.data, b.len);
    docBufFree(&b);
    free(data);
}
