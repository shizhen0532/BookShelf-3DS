/*
 * bookmark.c - v1.5 bookmark persistence (highlighted text ranges per book).
 *
 * File: sdmc:/3ds/Reader/bookmarks.txt (UTF-8 text, '\n' line ends):
 *
 *   BMSHELF1
 *   <path>\t<book_title>\t<page>\t<percent>\t<start>\t<end>\t<snippet>\t<created_ms>
 *
 * One bookmark per line, tab separated; the three text fields are escaped the
 * same way as the library cache (scan.c): '\' -> "\\", TAB -> "\t", LF -> "\n",
 * CR -> "\r". Malformed lines are skipped and the list is capped at
 * BOOKMARK_MAX. Writes go through docWriteFileAtomic(), which also creates the
 * parent directory and works around the real-3DS FatFS rename() limitation.
 */
#include "bookmark.h"

#include <stdlib.h>
#include <string.h>

#include "doc_priv.h"

#define BM_HEADER        "BMSHELF1"
#define BM_HEADER_LEN    8
#define BM_FIELD_COUNT   8
#define BM_FILE_CAP      (1024u * 1024u)   /* read/write budget: <= 1 MB */
#define BM_PAGE_MAX      1000000

/* ------------------------------------------------------------------------- */
/* small helpers                                                             */
/* ------------------------------------------------------------------------- */

/* UTF-8 safe truncation (same policy as scan.c's copyTrunc). */
static void bmCopyTrunc(char *dst, size_t cap, const char *src)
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
        if (n <= 0)
            n = 1;
        if (i + (size_t)n > cap - 1)
            break;
        memcpy(dst + i, src + i, (size_t)n);
        i += (size_t)n;
    }
    dst[i] = 0;
}

/* Copy a selection snippet: UTF-8 safe truncation, drops the in-band book-text
 * markers 0x01/0x02 (heading/inline-image) and turns other control characters
 * (paragraph breaks etc.) into single spaces so the snippet stays one line. */
static void bmCopySnippet(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0)
        return;
    dst[0] = 0;
    if (!src)
        return;
    size_t o = 0;
    for (const char *s = src; *s;) {
        uint32_t cp = 0;
        int n = docUtf8Decode(s, &cp);
        if (n <= 0)
            n = 1;
        if (cp == 0x01 || cp == 0x02 || cp == 0x7F) {
            s += n;                     /* in-band markers / DEL: drop */
            continue;
        }
        if (cp < 0x20) {                /* TAB/LF/CR ...: one space */
            if (o > 0 && o < cap - 1 && dst[o - 1] != ' ')
                dst[o++] = ' ';
            s += n;
            continue;
        }
        if (o + (size_t)n > cap - 1)
            break;
        memcpy(dst + o, s, (size_t)n);
        o += (size_t)n;
        s += n;
    }
    while (o > 0 && dst[o - 1] == ' ')
        o--;
    dst[o] = 0;
}

static bool bmParseU64(const char *s, uint64_t *out)
{
    if (!s || !*s)
        return false;
    uint64_t v = 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9')
            return false;
        const uint64_t d = (uint64_t)(*p - '0');
        if (v > (UINT64_MAX - d) / 10)
            return false;
        v = v * 10 + d;
    }
    *out = v;
    return true;
}

/* non-negative decimal int (page/percent); the stored range is validated by
 * the caller */
static bool bmParseInt(const char *s, int *out)
{
    if (!s || !*s)
        return false;
    if (*s == '-') {                    /* tolerate -1 = "unknown" */
        int v = 0;
        s++;
        if (!*s)
            return false;
        for (; *s; s++) {
            if (*s < '0' || *s > '9')
                return false;
            v = v * 10 + (*s - '0');
            if (v > BM_PAGE_MAX)
                return false;
        }
        *out = -v;
        return true;
    }
    int v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return false;
        v = v * 10 + (*s - '0');
        if (v > BM_PAGE_MAX)
            return false;
    }
    *out = v;
    return true;
}

static bool bmAppendEscaped(DocBuf *b, const char *s)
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

static void bmUnescapeInPlace(char *s)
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
static int bmSplitFields(char *s, char **fields, int max)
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

static int bmSafeCount(const BookmarkList *bm)
{
    if (!bm || bm->count <= 0)
        return 0;
    return bm->count > BOOKMARK_MAX ? BOOKMARK_MAX : bm->count;
}

static uint64_t bmNowMs(void)
{
    return (uint64_t)svcGetSystemTick() / (uint64_t)(SYSCLOCK_ARM11 / 1000);
}

/* ------------------------------------------------------------------------- */
/* line parse                                                                */
/* ------------------------------------------------------------------------- */

/* Parse one data line (header already stripped) into *out. The line buffer is
 * modified in place (fields split + unescaped). Returns false for malformed
 * lines, which the caller skips. */
static bool bmParseLine(char *line, Bookmark *out)
{
    char *fields[BM_FIELD_COUNT];
    if (bmSplitFields(line, fields, BM_FIELD_COUNT) != BM_FIELD_COUNT)
        return false;

    int page = 0, percent = 0;
    uint64_t start = 0, end = 0, created = 0;
    if (!bmParseInt(fields[2], &page) || !bmParseInt(fields[3], &percent))
        return false;
    if (!bmParseU64(fields[4], &start) || start > 0xFFFFFFFFull)
        return false;
    if (!bmParseU64(fields[5], &end) || end > 0xFFFFFFFFull)
        return false;
    if (!bmParseU64(fields[7], &created))
        return false;
    if (page < -1 || page > BM_PAGE_MAX)
        return false;
    if (percent < 0)
        percent = 0;
    if (percent > 100)
        percent = 100;

    bmUnescapeInPlace(fields[0]);
    bmUnescapeInPlace(fields[1]);
    bmUnescapeInPlace(fields[6]);
    if (!fields[0][0])
        return false;                   /* a bookmark without a book is useless */

    memset(out, 0, sizeof(*out));
    bmCopyTrunc(out->path, sizeof(out->path), fields[0]);
    bmCopyTrunc(out->book_title, sizeof(out->book_title), fields[1]);
    out->page = page;
    out->percent = percent;
    out->start = (uint32_t)start;
    out->end = (uint32_t)end;
    bmCopyTrunc(out->snippet, sizeof(out->snippet), fields[6]);
    out->created_ms = created;
    return true;
}

/* ------------------------------------------------------------------------- */
/* public API                                                                */
/* ------------------------------------------------------------------------- */

bool bookmarksLoad(BookmarkList *bm)
{
    if (!bm)
        return false;
    bm->count = 0;

    /* "file missing" is not an error: report an empty list. */
    FILE *probe = fopen(BOOKMARK_PATH, "rb");
    if (!probe)
        return true;
    fclose(probe);

    size_t len = 0;
    uint8_t *data = docReadWholeFile(BOOKMARK_PATH, &len, BM_FILE_CAP);
    if (!data) {
        docSetError("书签文件读取失败");
        return false;
    }
    if (len == 0) {
        free(data);
        return true;
    }
    char *p = (char *)data;
    char *end = p + len;
    char *nl = (char *)memchr(p, '\n', (size_t)(end - p));
    if (!nl) {                          /* no header line: corrupt -> empty */
        free(data);
        return true;
    }
    size_t hdrLen = (size_t)(nl - p);
    while (hdrLen > 0 && p[hdrLen - 1] == '\r')
        hdrLen--;
    if (hdrLen != BM_HEADER_LEN || memcmp(p, BM_HEADER, BM_HEADER_LEN) != 0) {
        free(data);                     /* not our format: ignore file */
        return true;
    }
    p = nl + 1;

    while (p < end && bm->count < BOOKMARK_MAX) {
        nl = (char *)memchr(p, '\n', (size_t)(end - p));
        char *le = nl ? nl : end;
        const char saved = *le;
        *le = 0;
        if (le > p && le[-1] == '\r')
            le[-1] = 0;
        if (*p) {
            Bookmark tmp;
            if (bmParseLine(p, &tmp))
                bm->items[bm->count++] = tmp;
        }
        *le = saved;
        p = le + 1;
    }
    free(data);
    return true;
}

bool bookmarksSave(const BookmarkList *bm)
{
    if (!bm)
        return false;
    const int count = bmSafeCount(bm);
    DocBuf b;
    if (!docBufInit(&b, 2048, BM_FILE_CAP)) {
        docSetError("书签文件写入失败");
        return false;
    }
    bool ok = docBufAppend(&b, BM_HEADER "\n", sizeof(BM_HEADER));
    for (int i = 0; ok && i < count; i++) {
        const Bookmark *m = &bm->items[i];
        char num[48];
        int n = 0;
        ok = bmAppendEscaped(&b, m->path) && docBufAppendChar(&b, '\t') &&
             bmAppendEscaped(&b, m->book_title) && docBufAppendChar(&b, '\t');
        n = snprintf(num, sizeof(num), "%d", m->page);
        ok = ok && n > 0 && docBufAppend(&b, num, (size_t)n) &&
             docBufAppendChar(&b, '\t');
        n = snprintf(num, sizeof(num), "%d", m->percent);
        ok = ok && n > 0 && docBufAppend(&b, num, (size_t)n) &&
             docBufAppendChar(&b, '\t');
        n = snprintf(num, sizeof(num), "%lu", (unsigned long)m->start);
        ok = ok && n > 0 && docBufAppend(&b, num, (size_t)n) &&
             docBufAppendChar(&b, '\t');
        n = snprintf(num, sizeof(num), "%lu", (unsigned long)m->end);
        ok = ok && n > 0 && docBufAppend(&b, num, (size_t)n) &&
             docBufAppendChar(&b, '\t');
        ok = ok && bmAppendEscaped(&b, m->snippet) &&
             docBufAppendChar(&b, '\t');
        n = snprintf(num, sizeof(num), "%llu",
                     (unsigned long long)m->created_ms);
        ok = ok && n > 0 && docBufAppend(&b, num, (size_t)n) &&
             docBufAppendChar(&b, '\n');
    }
    if (ok)
        ok = docWriteFileAtomic(BOOKMARK_PATH, b.data, b.len);
    if (!ok)
        docSetError("书签文件写入失败");
    docBufFree(&b);
    return ok;
}

int bookmarksAdd(BookmarkList *bm, const Bookmark *b)
{
    if (!bm || !b)
        return -1;

    Bookmark tmp;
    memset(&tmp, 0, sizeof(tmp));
    bmCopyTrunc(tmp.path, sizeof(tmp.path), b->path);
    bmCopyTrunc(tmp.book_title, sizeof(tmp.book_title), b->book_title);
    tmp.page = b->page;
    tmp.percent = b->percent < 0 ? 0 : (b->percent > 100 ? 100 : b->percent);
    tmp.start = b->start;
    tmp.end = b->end;
    bmCopySnippet(tmp.snippet, sizeof(tmp.snippet), b->snippet);
    tmp.created_ms = b->created_ms ? b->created_ms : bmNowMs();

    /* same book + same range + same page = the same bookmark: replace it */
    const int existing = bmSafeCount(bm);
    for (int i = 0; i < existing; i++) {
        const Bookmark *m = &bm->items[i];
        if (m->start == tmp.start && m->end == tmp.end &&
            m->page == tmp.page && strcmp(m->path, tmp.path) == 0) {
            bm->items[i] = tmp;
            return i;
        }
    }
    if (existing >= BOOKMARK_MAX)
        return -1;
    if (bm->count < 0)
        bm->count = 0;
    const int idx = bm->count;
    bm->items[idx] = tmp;
    bm->count = idx + 1;
    return idx;
}

bool bookmarksRemoveAt(BookmarkList *bm, int index)
{
    const int count = bmSafeCount(bm);
    if (!bm || index < 0 || index >= count)
        return false;
    for (int i = index; i + 1 < count; i++)
        bm->items[i] = bm->items[i + 1];
    bm->count = count - 1;
    if (bm->count > 0)
        memset(&bm->items[bm->count], 0, sizeof(bm->items[0]));
    return true;
}

int bookmarksCountForPath(const BookmarkList *bm, const char *path)
{
    if (!bm || !path || !path[0])
        return 0;
    const int count = bmSafeCount(bm);
    int n = 0;
    for (int i = 0; i < count; i++) {
        if (strcmp(bm->items[i].path, path) == 0)
            n++;
    }
    return n;
}
