/*
 * doc.c - document model core for BookShelf 3DS.
 *
 * Owns the Book lifecycle, the shared file/path/UTF-8/buffer utilities used by
 * doc_txt.c / doc_epub.c / doc_mobi.c / doc_img.c / scan.c, the accessors
 * declared in include/doc.h and the cover helpers (bookReadCover /
 * bookReadCoverFile).
 */
#include "doc_priv.h"
#include "doc_mobi.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------------- */
/* last error                                                                */
/* ------------------------------------------------------------------------- */

static char s_lastError[192] = "";

void docSetError(const char *msg)
{
    snprintf(s_lastError, sizeof(s_lastError), "%s", msg ? msg : "");
    if (msg && msg[0])
        printf("[doc] error: %s\n", msg);
}

void docSetErrorf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_lastError, sizeof(s_lastError), fmt, ap);
    va_end(ap);
    printf("[doc] error: %s\n", s_lastError);
}

const char *bookLastError(void)
{
    return s_lastError;
}

/* ------------------------------------------------------------------------- */
/* file helpers                                                              */
/* ------------------------------------------------------------------------- */

uint8_t *docReadWholeFile(const char *path, size_t *out_size, size_t cap)
{
    if (out_size)
        *out_size = 0;
    if (!path || !path[0])
        return NULL;
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    if (size < 0 || (size_t)size > cap || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    size_t len = (size_t)size;
    uint8_t *buf = (uint8_t *)malloc(len + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = len ? fread(buf, 1, len, f) : 0;
    bool ok = (got == len) && ferror(f) == 0;
    fclose(f);
    if (!ok) {
        free(buf);
        return NULL;
    }
    buf[len] = 0;
    if (out_size)
        *out_size = len;
    return buf;
}

uint8_t *docReadFileHead(const char *path, size_t max_bytes, size_t *out_len)
{
    if (out_len)
        *out_len = 0;
    if (!path || !path[0] || max_bytes == 0)
        return NULL;
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint8_t *buf = (uint8_t *)malloc(max_bytes + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, max_bytes, f);
    bool bad = ferror(f) != 0;
    fclose(f);
    if (bad) {
        free(buf);
        return NULL;
    }
    buf[got] = 0;
    if (out_len)
        *out_len = got;
    return buf;
}

bool docMakeDirs(const char *path)
{
    if (!path || !path[0])
        return false;
    struct stat st;
    if (stat(path, &st) == 0)
        return S_ISDIR(st.st_mode);
    char tmp[BOOK_PATH_MAX];
    if (strlen(path) >= sizeof(tmp))
        return false;
    strcpy(tmp, path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = 0;
        if (strlen(tmp) > 5) /* skip "sdmc:" */
            (void)mkdir(tmp, 0777);
        *p = '/';
    }
    (void)mkdir(tmp, 0777);
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool docEnsureParentDir(const char *path)
{
    char dir[BOOK_PATH_MAX];
    docPathDir(path, dir, sizeof(dir));
    if (!dir[0])
        return true;
    return docMakeDirs(dir);
}

bool docWriteFileAtomic(const char *path, const void *data, size_t len)
{
    if (!path || !path[0])
        return false;
    docEnsureParentDir(path);
    char tmp[BOOK_PATH_MAX + 8];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n < 0 || (size_t)n >= sizeof(tmp))
        return false;
    FILE *f = fopen(tmp, "wb");
    if (!f)
        return false;
    bool ok = len == 0 || fwrite(data, 1, len, f) == len;
    if (ok)
        ok = fflush(f) == 0;
    if (ok)
        (void)fsync(fileno(f));   /* best effort: some devoptabs lack fsync */
    if (fclose(f) != 0)
        ok = false;
    if (!ok) {
        remove(tmp);
        return false;
    }
    /* libctru's FatFS rename() does not overwrite an existing destination
     * (f_rename -> FR_EXIST), while newlib callers expect POSIX replace
     * semantics. On the real 3DS this made every *subsequent* atomic save fail
     * (progress.txt/library.txt froze at their first version). Try the plain
     * rename first (works on emulators), then remove+rename, then direct write. */
    if (rename(tmp, path) != 0) {
        remove(path);
        if (rename(tmp, path) != 0) {
            remove(tmp);
            FILE *g = fopen(path, "wb");
            if (!g)
                return false;
            bool ok2 = len == 0 || fwrite(data, 1, len, g) == len;
            if (ok2)
                ok2 = fflush(g) == 0;
            if (ok2)
                (void)fsync(fileno(g));
            if (fclose(g) != 0)
                ok2 = false;
            return ok2;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* path helpers                                                              */
/* ------------------------------------------------------------------------- */

const char *docPathBase(const char *path)
{
    if (!path)
        return "";
    const char *slash = strrchr(path, '/');
    if (!slash)
        slash = strrchr(path, '\\');
    return slash ? slash + 1 : path;
}

void docPathDir(const char *path, char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    out[0] = 0;
    if (!path)
        return;
    const char *slash = strrchr(path, '/');
    if (!slash)
        slash = strrchr(path, '\\');
    if (!slash)
        return;
    size_t n = (size_t)(slash - path);
    if (n >= cap)
        n = cap - 1;
    memcpy(out, path, n);
    out[n] = 0;
}

/* Resolve "." / ".." / duplicate slashes in place, no leading slash. */
static void normalizeRelative(char *s)
{
    char *w = s;
    char *r = s;
    while (*r == '/')
        r++;
    while (*r) {
        if (r[0] == '.' && (r[1] == '/' || r[1] == 0)) {
            r += (r[1] == '/') ? 2 : 1;
            continue;
        }
        if (r[0] == '.' && r[1] == '.' && (r[2] == '/' || r[2] == 0)) {
            if (w != s) {
                w--;
                while (w > s && w[-1] != '/')
                    w--;
            }
            r += (r[2] == 0) ? 2 : 3;
            continue;
        }
        if (*r == '/') {
            if (w != s && w[-1] != '/')
                *w++ = '/';
            r++;
            continue;
        }
        *w++ = *r++;
    }
    if (w > s && w[-1] == '/')
        w--;
    *w = 0;
}

void docUrlDecode(char *s)
{
    if (!s)
        return;
    char *w = s;
    for (char *r = s; *r;) {
        if (r[0] == '%' && isxdigit((unsigned char)r[1]) &&
            isxdigit((unsigned char)r[2])) {
            int hi = isdigit((unsigned char)r[1]) ? r[1] - '0'
                                                  : (toupper((unsigned char)r[1]) - 'A' + 10);
            int lo = isdigit((unsigned char)r[2]) ? r[2] - '0'
                                                  : (toupper((unsigned char)r[2]) - 'A' + 10);
            *w++ = (char)((hi << 4) | lo);
            r += 3;
        } else {
            *w++ = *r++;
        }
    }
    *w = 0;
}

/* Absolute URL ("http:", "https:", "data:", "file:")? */
static bool hasUrlScheme(const char *s)
{
    if (!isalpha((unsigned char)s[0]))
        return false;
    const char *p = s + 1;
    while (isalnum((unsigned char)*p) || *p == '+' || *p == '-' || *p == '.')
        p++;
    return *p == ':';
}

bool docPathJoin(char *out, size_t cap, const char *dir, const char *rel)
{
    if (!out || cap == 0 || !rel)
        return false;
    out[0] = 0;
    while (*rel == ' ' || *rel == '\t' || *rel == '\r' || *rel == '\n')
        rel++;
    if (!rel[0])
        return false;
    if (hasUrlScheme(rel))
        return false;

    char combined[BOOK_PATH_MAX * 2];
    if (rel[0] == '/') {
        snprintf(combined, sizeof(combined), "%s", rel + 1);
    } else if (dir && dir[0]) {
        snprintf(combined, sizeof(combined), "%s/%s", dir, rel);
    } else {
        snprintf(combined, sizeof(combined), "%s", rel);
    }
    /* strip fragment / query which are not part of the zip name */
    char *hash = strchr(combined, '#');
    if (hash)
        *hash = 0;
    char *query = strchr(combined, '?');
    if (query)
        *query = 0;
    docUrlDecode(combined);
    normalizeRelative(combined);
    size_t n = strlen(combined);
    if (n == 0 || n >= cap)
        return false;
    memcpy(out, combined, n + 1);
    return true;
}

bool docHasExt(const char *path, const char *ext)
{
    if (!path || !ext || !ext[0])
        return false;
    const char *dot = strrchr(docPathBase(path), '.');
    if (!dot || !dot[1])
        return false;
    dot++;
    size_t n = strlen(dot);
    if (n != strlen(ext))
        return false;
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)dot[i]) != tolower((unsigned char)ext[i]))
            return false;
    }
    return true;
}

bool docIsImageName(const char *name)
{
    return docHasExt(name, "jpg") || docHasExt(name, "jpeg") ||
           docHasExt(name, "png");
}

/* ------------------------------------------------------------------------- */
/* UTF-8 helpers                                                             */
/* ------------------------------------------------------------------------- */

int docUtf8Decode(const char *s, uint32_t *cp)
{
    const uint8_t *p = (const uint8_t *)s;
    uint8_t c = p[0];
    if (c < 0x80) {
        if (cp)
            *cp = c;
        return 1;
    }
    int n;
    uint32_t v, min;
    if ((c & 0xE0) == 0xC0) {
        n = 2;
        v = c & 0x1Fu;
        min = 0x80;
    } else if ((c & 0xF0) == 0xE0) {
        n = 3;
        v = c & 0x0Fu;
        min = 0x800;
    } else if ((c & 0xF8) == 0xF0) {
        n = 4;
        v = c & 0x07u;
        min = 0x10000;
    } else {
        if (cp)
            *cp = 0xFFFD;
        return 1;
    }
    for (int i = 1; i < n; i++) {
        uint8_t cc = p[i];
        if ((cc & 0xC0) != 0x80) {
            if (cp)
                *cp = 0xFFFD;
            return i;
        }
        v = (v << 6) | (cc & 0x3Fu);
    }
    if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) {
        if (cp)
            *cp = 0xFFFD;
        return n;
    }
    if (cp)
        *cp = v;
    return n;
}

int docUtf8Encode(uint32_t cp, char out[4])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

int docUtf8Count(const char *s)
{
    int count = 0;
    if (!s)
        return 0;
    while (*s) {
        uint32_t cp;
        int n = docUtf8Decode(s, &cp);
        (void)cp;
        s += n;
        count++;
    }
    return count;
}

bool docUtf8Valid(const uint8_t *data, size_t len)
{
    size_t i = 0;
    while (i < len) {
        uint8_t c = data[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        int n;
        uint32_t v, min;
        if ((c & 0xE0) == 0xC0) {
            n = 2;
            v = c & 0x1Fu;
            min = 0x80;
        } else if ((c & 0xF0) == 0xE0) {
            n = 3;
            v = c & 0x0Fu;
            min = 0x800;
        } else if ((c & 0xF8) == 0xF0) {
            n = 4;
            v = c & 0x07u;
            min = 0x10000;
        } else {
            return false;
        }
        if (i + (size_t)n > len)
            return false;
        for (int k = 1; k < n; k++) {
            uint8_t cc = data[i + (size_t)k];
            if ((cc & 0xC0) != 0x80)
                return false;
            v = (v << 6) | (cc & 0x3Fu);
        }
        if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF))
            return false;
        i += (size_t)n;
    }
    return true;
}

bool docIsCjk(uint32_t cp)
{
    return (cp >= 0x2E80 && cp <= 0x9FFF) ||   /* radicals, kana, CJK, punct */
           (cp >= 0xAC00 && cp <= 0xD7AF) ||   /* Hangul syllables          */
           (cp >= 0xF900 && cp <= 0xFAFF) ||   /* CJK compatibility ideographs */
           (cp >= 0xFE30 && cp <= 0xFE4F) ||   /* CJK compatibility forms  */
           (cp >= 0xFF00 && cp <= 0xFFEF) ||   /* full-width forms         */
           (cp >= 0x20000 && cp <= 0x2FFFF);   /* CJK extension B+         */
}

/* ------------------------------------------------------------------------- */
/* growable buffer                                                           */
/* ------------------------------------------------------------------------- */

bool docBufInit(DocBuf *b, size_t initial, size_t hard_cap)
{
    if (!b)
        return false;
    memset(b, 0, sizeof(*b));
    if (initial < 64)
        initial = 64;
    if (hard_cap < initial)
        hard_cap = initial;
    b->data = (char *)malloc(initial);
    if (!b->data)
        return false;
    b->cap = initial;
    b->hard_cap = hard_cap;
    return true;
}

bool docBufReserve(DocBuf *b, size_t extra)
{
    if (!b || !b->data)
        return false;
    if (b->len + extra <= b->cap)
        return true;
    if (b->len + extra > b->hard_cap) {
        b->overflow = true;
        return false;
    }
    size_t want = b->len + extra;
    size_t ncap = b->cap;
    while (ncap < want) {
        size_t next = ncap * 2;
        if (next > b->hard_cap + 1)
            next = b->hard_cap + 1;
        if (next <= ncap) {
            b->overflow = true;
            return false;
        }
        ncap = next;
    }
    char *n = (char *)realloc(b->data, ncap);
    if (!n) {
        b->overflow = true;
        return false;
    }
    b->data = n;
    b->cap = ncap;
    return true;
}

bool docBufAppend(DocBuf *b, const void *p, size_t n)
{
    if (!b || !p || n == 0)
        return true;
    if (!docBufReserve(b, n))
        return false;
    memcpy(b->data + b->len, p, n);
    b->len += n;
    return true;
}

bool docBufAppendChar(DocBuf *b, char c)
{
    if (!docBufReserve(b, 1))
        return false;
    b->data[b->len++] = c;
    return true;
}

bool docBufAppendUtf8(DocBuf *b, uint32_t cp)
{
    char tmp[4];
    int n = docUtf8Encode(cp, tmp);
    return docBufAppend(b, tmp, (size_t)n);
}

void docBufFree(DocBuf *b)
{
    if (!b)
        return;
    free(b->data);
    memset(b, 0, sizeof(*b));
}

/* ------------------------------------------------------------------------- */
/* Book arrays                                                               */
/* ------------------------------------------------------------------------- */

static void copyUtf8Trunc(char *dst, size_t cap, const char *src)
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

bool docAddImage(Book *b, uint32_t storage, const char *ref)
{
    if (!b || !ref || !ref[0])
        return false;
    if (strlen(ref) >= BOOK_PATH_MAX)
        return false;
    if (b->image_count >= BOOK_MAX_IMAGES)
        return true; /* silently drop beyond contract limit */
    BookImageRef *n = (BookImageRef *)realloc(
        b->images, (size_t)(b->image_count + 1) * sizeof(BookImageRef));
    if (!n)
        return false;
    b->images = n;
    BookImageRef *r = &b->images[b->image_count];
    r->storage = storage;
    memcpy(r->ref, ref, strlen(ref) + 1);
    b->image_count++;
    return true;
}

bool docAddChapter(Book *b, const char *title, uint32_t text_offset)
{
    if (!b)
        return false;
    if (b->chapter_count >= BOOK_MAX_CHAPTERS)
        return true;
    BookChapter *n = (BookChapter *)realloc(
        b->chapters, (size_t)(b->chapter_count + 1) * sizeof(BookChapter));
    if (!n)
        return false;
    b->chapters = n;
    BookChapter *c = &b->chapters[b->chapter_count];
    copyUtf8Trunc(c->title, sizeof(c->title), title ? title : "");
    c->text_offset = text_offset;
    b->chapter_count++;
    return true;
}

/* ------------------------------------------------------------------------- */
/* open / close / accessors                                                  */
/* ------------------------------------------------------------------------- */

static void fillFallbackTitle(Book *b)
{
    struct stat st;
    bool isDir = stat(b->meta.path, &st) == 0 && S_ISDIR(st.st_mode);
    char name[BOOK_TITLE_MAX];
    copyUtf8Trunc(name, sizeof(name), docPathBase(b->meta.path));
    if (!isDir) {
        char *dot = strrchr(name, '.');
        if (dot && dot != name)
            *dot = 0;
    }
    copyUtf8Trunc(b->meta.title, sizeof(b->meta.title), name);
}

Book *bookOpen(const BookMeta *meta)
{
    s_lastError[0] = 0;
    if (!meta || !meta->path[0]) {
        docSetError("无效路径");
        return NULL;
    }
    if (meta->kind != BOOK_EPUB && meta->kind != BOOK_TXT &&
        meta->kind != BOOK_IMAGES && meta->kind != BOOK_MOBI) {
        docSetError("格式不支持");
        return NULL;
    }
    Book *b = (Book *)calloc(1, sizeof(Book));
    if (!b) {
        docSetError("内存不足");
        return NULL;
    }
    b->meta = *meta;
    b->cover_image_index = -1;
    if (!b->meta.title[0])
        fillFallbackTitle(b);

    bool ok = false;
    switch (b->meta.kind) {
    case BOOK_EPUB:
        ok = docEpubOpen(b);
        break;
    case BOOK_TXT:
        ok = docTxtOpen(b);
        break;
    case BOOK_IMAGES:
        ok = docImagesOpen(b);
        break;
    case BOOK_MOBI:
        ok = docMobiOpen(b);
        break;
    }
    if (!ok) {
        if (!s_lastError[0])
            docSetError("无法打开文件");
        printf("[doc] open failed: %s\n", b->meta.path);
        bookClose(b);
        return NULL;
    }
    printf("[doc] open ok: %s kind=%d text=%u ch=%d img=%d\n", b->meta.path,
           (int)b->meta.kind, (unsigned)b->text_len, b->chapter_count,
           b->image_count);
    return b;
}

void bookClose(Book *b)
{
    if (!b)
        return;
    free(b->text);
    free(b->chapters);
    free(b->images);
    if (b->zip)
        zipClose(b->zip);
    free(b);
}

const BookMeta *bookMeta(const Book *b)
{
    return b ? &b->meta : NULL;
}

BookKind bookKind(const Book *b)
{
    return b ? b->meta.kind : BOOK_TXT;
}

const char *bookText(const Book *b, size_t *len)
{
    if (len)
        *len = (b && b->text) ? b->text_len : 0;
    return b ? b->text : NULL;
}

int bookChapterCount(const Book *b)
{
    return b ? b->chapter_count : 0;
}

const BookChapter *bookChapters(const Book *b)
{
    return b ? b->chapters : NULL;
}

int bookImageCount(const Book *b)
{
    return b ? b->image_count : 0;
}

const BookImageRef *bookImageRef(const Book *b, int index)
{
    if (!b || index < 0 || index >= b->image_count)
        return NULL;
    return &b->images[index];
}

uint8_t *bookReadImage(Book *b, int index, size_t *out_size)
{
    if (out_size)
        *out_size = 0;
    if (!b || index < 0 || index >= b->image_count)
        return NULL;
    const BookImageRef *r = &b->images[index];
    if (r->storage == DOC_IMAGE_STORAGE_ZIP)
        return b->zip ? zipRead(b->zip, r->ref, out_size) : NULL;
    if (r->storage == DOC_IMAGE_STORAGE_MOBI)
        return docMobiReadImage(b->meta.path, atoi(r->ref), out_size);
    return docReadWholeFile(r->ref, out_size, DOC_MAX_IMAGE_BYTES);
}

uint8_t *bookReadCover(Book *b, size_t *out_size)
{
    if (out_size)
        *out_size = 0;
    if (!b)
        return NULL;
    if (b->meta.kind == BOOK_IMAGES)
        return bookReadImage(b, 0, out_size);
    if (b->meta.kind == BOOK_TXT)
        return NULL;
    if (b->cover_ref[0]) {
        if (b->cover_storage == DOC_IMAGE_STORAGE_ZIP)
            return b->zip ? zipRead(b->zip, b->cover_ref, out_size) : NULL;
        if (b->cover_storage == DOC_IMAGE_STORAGE_MOBI)
            return docMobiReadImage(b->meta.path, atoi(b->cover_ref), out_size);
        return docReadWholeFile(b->cover_ref, out_size, DOC_MAX_IMAGE_BYTES);
    }
    if (b->cover_image_index >= 0)
        return bookReadImage(b, b->cover_image_index, out_size);
    return NULL;
}

uint8_t *bookReadCoverFile(const char *path, size_t *out_size)
{
    if (out_size)
        *out_size = 0;
    if (!path || !path[0])
        return NULL;
    if (docHasExt(path, "txt"))
        return NULL;
    if (docHasExt(path, "epub"))
        return docEpubReadCoverFile(path, out_size);
    if (docHasExt(path, "mobi") || docHasExt(path, "prc") ||
        docHasExt(path, "azw"))
        return docMobiReadCoverFile(path, out_size);
    if (docHasExt(path, "cbz") || docHasExt(path, "zip"))
        return docImagesReadCoverFile(path, out_size);
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode))
        return docImagesReadCoverFile(path, out_size);
    return NULL;
}
