/*
 * doc_epub.c - EPUB2/EPUB3 books for BookShelf 3DS.
 *
 * Pipeline: zip (zipwrap) -> META-INF/container.xml -> OPF (metadata/manifest/
 * spine/cover) -> each spine XHTML decoded and flattened into the text flow
 * ('\n' paragraphs, 0x01 heading lines, 0x02 inline image markers + ordered
 * BookImageRef list resolved relative to the spine document).
 * Chapters: NCX (EPUB2) or nav.xhtml (EPUB3), fallback one per spine item.
 *
 * A deliberately small hand-written XML/HTML scanner is used - no expat, no
 * full DOM: tags, attributes (single/double quotes), entities, namespace
 * prefixes, comments/PI/CDATA skipping are all that EPUBs need.
 */
#include "doc_priv.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define EPUB_XML_CAP       (8u * 1024u * 1024u)
#define EPUB_MAX_ITEMS     4096
#define EPUB_TAG_MAX       64

/* ======================================================================== */
/* tiny XML scanner                                                         */
/* ======================================================================== */

typedef struct {
    const char *name;     /* includes namespace prefix */
    size_t      nameLen;
    const char *attrs;    /* raw attribute text between name and '>' */
    size_t      attrsLen;
    bool        closing;
    bool        selfClose;
} XTag;

static bool isXmlSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool isNameChar(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == ':' || c == '-' ||
           c == '.' || (unsigned char)c >= 0x80;
}

/* *pp must point at '<'. Parses the tag and advances past '>'. Comments,
 * processing instructions, DOCTYPE and CDATA sections are skipped. */
static bool xmlNextTag(const char **pp, const char *end, XTag *t)
{
    const char *p = *pp;
    for (;;) {
        if (p >= end)
            return false;
        if (*p != '<') {
            p++;
            continue;
        }
        if (p + 3 < end && p[1] == '!' && p[2] == '-' && p[3] == '-') {
            const char *q = p + 4;
            while (q + 2 < end && !(q[0] == '-' && q[1] == '-' && q[2] == '>'))
                q++;
            p = (q + 2 < end) ? q + 3 : end;
            continue;
        }
        if (p + 8 < end && memcmp(p, "<![CDATA", 8) == 0) {
            const char *q = p + 8;
            while (q + 2 < end && !(q[0] == ']' && q[1] == ']' && q[2] == '>'))
                q++;
            p = (q + 2 < end) ? q + 3 : end;
            continue;
        }
        if (p + 1 < end && (p[1] == '!' || p[1] == '?')) {
            const char *q = p + 2;
            while (q < end && *q != '>')
                q++;
            p = (q < end) ? q + 1 : end;
            continue;
        }
        break;
    }

    const char *base = p + 1;
    t->closing = false;
    if (base < end && *base == '/') {
        t->closing = true;
        base++;
    }
    const char *nameStart = base;
    while (base < end && isNameChar(*base))
        base++;
    if (base == nameStart) {
        /* not a tag after all - skip this '<' */
        *pp = nameStart < end ? nameStart : end;
        return false;
    }
    t->name = nameStart;
    t->nameLen = (size_t)(base - nameStart);

    /* find the tag end, honouring quoted attribute values */
    const char *tagEnd = base;
    char quote = 0;
    while (tagEnd < end) {
        char c = *tagEnd;
        if (quote) {
            if (c == quote)
                quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            break;
        }
        tagEnd++;
    }
    if (tagEnd >= end) {
        *pp = end;
        return false;
    }
    const char *attrsEnd = tagEnd;
    t->selfClose = false;
    while (attrsEnd > base && isXmlSpace(attrsEnd[-1]))
        attrsEnd--;
    if (attrsEnd > base && attrsEnd[-1] == '/') {
        t->selfClose = true;
        attrsEnd--;
        while (attrsEnd > base && isXmlSpace(attrsEnd[-1]))
            attrsEnd--;
    }
    t->attrs = base;
    t->attrsLen = (size_t)(attrsEnd - base);
    *pp = tagEnd + 1;
    return true;
}

/* local part of an XML name (after ':') */
static const char *localName(const char *name, size_t len, size_t *outLen)
{
    const char *colon = (const char *)memchr(name, ':', len);
    if (colon) {
        *outLen = len - (size_t)(colon + 1 - name);
        return colon + 1;
    }
    *outLen = len;
    return name;
}

/* case-insensitive compare of the local tag name */
static bool nameIs(const XTag *t, const char *want)
{
    size_t n;
    const char *local = localName(t->name, t->nameLen, &n);
    size_t w = strlen(want);
    if (n != w)
        return false;
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)local[i]) != tolower((unsigned char)want[i]))
            return false;
    }
    return true;
}

static const char *findCi(const char *s, const char *end, const char *needle)
{
    size_t nl = strlen(needle);
    if (nl == 0 || (size_t)(end - s) < nl)
        return NULL;
    for (const char *p = s; p + nl <= end; p++) {
        size_t i = 0;
        while (i < nl &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nl)
            return p;
    }
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* attributes                                                               */
/* ------------------------------------------------------------------------ */

static bool attrNameMatches(const char *name, size_t len, const char *want,
                            bool matchLocal)
{
    if (matchLocal) {
        size_t n;
        const char *local = localName(name, len, &n);
        name = local;
        len = n;
    }
    size_t w = strlen(want);
    if (len != w)
        return false;
    return memcmp(name, want, w) == 0;
}

static bool attrGet(const char *attrs, size_t len, const char *want,
                    bool matchLocal, const char **val, size_t *vlen)
{
    size_t i = 0;
    while (i < len) {
        while (i < len && isXmlSpace(attrs[i]))
            i++;
        size_t ns = i;
        while (i < len && attrs[i] != '=' && !isXmlSpace(attrs[i]))
            i++;
        size_t nl = i - ns;
        while (i < len && isXmlSpace(attrs[i]))
            i++;
        if (i >= len || attrs[i] != '=') {
            while (i < len && !isXmlSpace(attrs[i]))
                i++;
            continue;
        }
        i++; /* '=' */
        while (i < len && isXmlSpace(attrs[i]))
            i++;
        if (i >= len)
            break;
        char quote = attrs[i];
        if (quote != '"' && quote != '\'') {
            size_t vs = i;
            while (i < len && !isXmlSpace(attrs[i]))
                i++;
            if (attrNameMatches(attrs + ns, nl, want, matchLocal)) {
                *val = attrs + vs;
                *vlen = i - vs;
                return true;
            }
            continue;
        }
        i++;
        size_t vs = i;
        while (i < len && attrs[i] != quote)
            i++;
        size_t vl = i - vs;
        if (attrNameMatches(attrs + ns, nl, want, matchLocal)) {
            *val = attrs + vs;
            *vlen = vl;
            return true;
        }
        if (i < len)
            i++;
    }
    return false;
}

static bool attrGetStr(const XTag *t, const char *want, bool matchLocal,
                       char *out, size_t cap)
{
    const char *v;
    size_t vl;
    if (!attrGet(t->attrs, t->attrsLen, want, matchLocal, &v, &vl))
        return false;
    if (vl >= cap)
        vl = cap - 1;
    memcpy(out, v, vl);
    out[vl] = 0;
    return true;
}

/* whitespace separated token match, case-insensitive */
static bool valueHasToken(const char *v, size_t len, const char *token)
{
    size_t i = 0;
    size_t tl = strlen(token);
    while (i < len) {
        while (i < len && isXmlSpace(v[i]))
            i++;
        size_t s = i;
        while (i < len && !isXmlSpace(v[i]))
            i++;
        if (i - s == tl) {
            size_t k = 0;
            while (k < tl &&
                   tolower((unsigned char)v[s + k]) ==
                       tolower((unsigned char)token[k]))
                k++;
            if (k == tl)
                return true;
        }
    }
    return false;
}

static bool attrHasToken(const XTag *t, const char *name, bool matchLocal,
                         const char *token)
{
    const char *v;
    size_t vl;
    if (!attrGet(t->attrs, t->attrsLen, name, matchLocal, &v, &vl))
        return false;
    return valueHasToken(v, vl, token);
}

/* ------------------------------------------------------------------------ */
/* entity decoding                                                          */
/* ------------------------------------------------------------------------ */

static bool decodeEntity(const char *s, const char *end, size_t *used,
                         uint32_t *cp)
{
    if (s >= end || s[0] != '&')
        return false;
    const char *semi = (const char *)memchr(s, ';', (size_t)(end - s));
    if (!semi || semi - s > 16)
        return false;
    size_t n = (size_t)(semi - s) - 1;
    if (n == 0)
        return false;
    const char *name = s + 1;

    if (name[0] == '#') {
        uint32_t v = 0;
        bool ok = false;
        if (n >= 2 && (name[1] == 'x' || name[1] == 'X')) {
            for (size_t i = 2; i < n; i++) {
                char c = name[i];
                if (!isxdigit((unsigned char)c))
                    return false;
                v = v * 16 + (uint32_t)(isdigit((unsigned char)c)
                                            ? c - '0'
                                            : (tolower((unsigned char)c) - 'a' + 10));
                ok = true;
            }
        } else {
            for (size_t i = 1; i < n; i++) {
                char c = name[i];
                if (!isdigit((unsigned char)c))
                    return false;
                v = v * 10 + (uint32_t)(c - '0');
                ok = true;
            }
        }
        if (!ok)
            return false;
        if (v == 0 || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF))
            v = 0xFFFD;
        if (v < 0x20 && v != '\t' && v != '\n' && v != '\r')
            v = ' ';
        *cp = v;
        *used = (size_t)(semi - s) + 1;
        return true;
    }

    static const struct {
        const char *name;
        uint32_t    cp;
    } kEntities[] = {
        {"amp", '&'},          {"lt", '<'},          {"gt", '>'},
        {"quot", '"'},         {"apos", '\''},       {"nbsp", ' '},
        {"hellip", 0x2026},    {"mdash", 0x2014},    {"ndash", 0x2013},
        {"ldquo", 0x201C},     {"rdquo", 0x201D},    {"lsquo", 0x2018},
        {"rsquo", 0x2019},     {"middot", 0x00B7},   {"bull", 0x2022},
        {"copy", 0x00A9},      {"reg", 0x00AE},      {"trade", 0x2122},
        {"emsp", 0x2003},      {"ensp", 0x2002},     {"thinsp", 0x2009},
        {"laquo", 0x00AB},     {"raquo", 0x00BB},    {"times", 0x00D7},
        {"divide", 0x00F7},    {"deg", 0x00B0},      {"plusmn", 0x00B1},
        {"frac12", 0x00BD},    {"sect", 0x00A7},     {"para", 0x00B6},
        {"prime", 0x2032},     {"Prime", 0x2033},    {"larr", 0x2190},
        {"rarr", 0x2192},      {"uarr", 0x2191},     {"darr", 0x2193},
        {"harr", 0x2194},      {"loz", 0x25CA},      {"spades", 0x2660},
        {"clubs", 0x2663},     {"hearts", 0x2665},   {"diams", 0x2666},
        {"alpha", 0x3B1},      {"beta", 0x3B2},      {"gamma", 0x3B3},
        {"delta", 0x3B4},      {"pi", 0x3C0},        {"omega", 0x3C9},
    };
    for (size_t i = 0; i < sizeof(kEntities) / sizeof(kEntities[0]); i++) {
        size_t el = strlen(kEntities[i].name);
        if (el == n && memcmp(name, kEntities[i].name, el) == 0) {
            *cp = kEntities[i].cp;
            *used = (size_t)(semi - s) + 1;
            return true;
        }
    }
    return false;
}

static void decodeCopy(const char *src, size_t n, char *dst, size_t cap)
{
    if (!dst || cap == 0)
        return;
    size_t o = 0;
    size_t i = 0;
    while (i < n) {
        if (src[i] == '&') {
            uint32_t cp;
            size_t used;
            if (decodeEntity(src + i, src + n, &used, &cp)) {
                char tmp[4];
                int l = docUtf8Encode(cp, tmp);
                if (o + (size_t)l < cap) {
                    memcpy(dst + o, tmp, (size_t)l);
                    o += (size_t)l;
                }
                i += used;
                continue;
            }
        }
        if (o + 1 < cap)
            dst[o++] = src[i];
        i++;
    }
    dst[o] = 0;
}

/* Attribute value with XML entities decoded (paths/hrefs can be "a&amp;b"). */
static bool attrGetDecodedStr(const XTag *t, const char *want, bool matchLocal,
                              char *out, size_t cap)
{
    const char *v;
    size_t vl;
    if (!attrGet(t->attrs, t->attrsLen, want, matchLocal, &v, &vl))
        return false;
    decodeCopy(v, vl, out, cap);
    return out[0] != 0;
}

static bool appendDecoded(DocBuf *out, const char *src, size_t n)
{
    size_t i = 0;
    while (i < n) {
        if (src[i] == '&') {
            uint32_t cp;
            size_t used;
            if (decodeEntity(src + i, src + n, &used, &cp)) {
                if (!docBufAppendUtf8(out, cp))
                    return false;
                i += used;
                continue;
            }
        }
        if (!docBufAppendChar(out, src[i]))
            return false;
        i++;
    }
    return true;
}

/* ------------------------------------------------------------------------ */
/* XML file decoding: BOM / declared charset / UTF-8 validation / GBK       */
/* ------------------------------------------------------------------------ */

static int declaredEncoding(const uint8_t *data, size_t len)
{
    size_t scan = len > 512 ? 512 : len;
    const char *s = (const char *)data;
    const char *end = s + scan;
    const char *p = findCi(s, end, "encoding");
    if (!p)
        p = findCi(s, end, "charset");
    if (!p)
        return -1;
    const char *q = p + 8;
    while (q < end && *q != '=')
        q++;
    if (q >= end)
        return -1;
    q++;
    while (q < end && (*q == ' ' || *q == '\t' || *q == '"' || *q == '\''))
        q++;
    char enc[24];
    size_t n = 0;
    while (q < end && n < sizeof(enc) - 1 &&
           (isalnum((unsigned char)*q) || *q == '-' || *q == '_')) {
        enc[n++] = (char)tolower((unsigned char)*q);
        q++;
    }
    enc[n] = 0;
    if (!strcmp(enc, "utf-8") || !strcmp(enc, "utf8"))
        return DOC_ENC_UTF8;
    if (!strcmp(enc, "gbk") || !strcmp(enc, "gb2312") ||
        !strcmp(enc, "gb18030") || !strcmp(enc, "cp936"))
        return DOC_ENC_GBK;
    if (!strcmp(enc, "utf-16") || !strcmp(enc, "utf-16le"))
        return DOC_ENC_UTF16LE;
    if (!strcmp(enc, "utf-16be"))
        return DOC_ENC_UTF16BE;
    return -1;
}

static char *xmlDecodeAlloc(const uint8_t *data, size_t len, size_t *out_len)
{
    if (out_len)
        *out_len = 0;
    if (!data || len == 0)
        return NULL;
    int enc = -1;
    if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF)
        enc = DOC_ENC_UTF8;
    else if (len >= 2 && data[0] == 0xFF && data[1] == 0xFE)
        enc = DOC_ENC_UTF16LE;
    else if (len >= 2 && data[0] == 0xFE && data[1] == 0xFF)
        enc = DOC_ENC_UTF16BE;
    if (enc < 0)
        enc = declaredEncoding(data, len);
    if (enc < 0)
        enc = docUtf8Valid(data, len) ? DOC_ENC_UTF8 : DOC_ENC_GBK;
    return docBytesToUtf8(data, len, enc, EPUB_XML_CAP, out_len);
}

/* ======================================================================== */
/* OPF package                                                              */
/* ======================================================================== */

typedef struct {
    char *id;
    char *href;   /* fully resolved zip entry path */
    char *media;
    char *props;
} EpubItem;

typedef struct {
    EpubItem *items;
    int       itemCount;
    int       itemCap;
    int      *spine;      /* item indices */
    int       spineCount;
    int       spineCap;
    char      ncxId[BOOK_CHAPTER_MAX];
    char      title[BOOK_TITLE_MAX];
    char      author[BOOK_AUTHOR_MAX];
    int       coverIndex;
} EpubPkg;

static char *dupStr(const char *s)
{
    if (!s)
        return NULL;
    size_t n = strlen(s);
    char *d = (char *)malloc(n + 1);
    if (d)
        memcpy(d, s, n + 1);
    return d;
}

static void epkgInit(EpubPkg *pkg)
{
    memset(pkg, 0, sizeof(*pkg));
    pkg->coverIndex = -1;
}

static void epkgFree(EpubPkg *pkg)
{
    if (!pkg)
        return;
    for (int i = 0; i < pkg->itemCount; i++) {
        free(pkg->items[i].id);
        free(pkg->items[i].href);
        free(pkg->items[i].media);
        free(pkg->items[i].props);
    }
    free(pkg->items);
    free(pkg->spine);
    memset(pkg, 0, sizeof(*pkg));
}

static int epkgAddItem(EpubPkg *pkg, const char *id, const char *href,
                       const char *media, const char *props)
{
    if (!id || !id[0] || !href || !href[0])
        return -1;
    if (pkg->itemCount >= EPUB_MAX_ITEMS)
        return -1;
    if (pkg->itemCount >= pkg->itemCap) {
        int cap = pkg->itemCap ? pkg->itemCap * 2 : 32;
        EpubItem *n = (EpubItem *)realloc(pkg->items,
                                          (size_t)cap * sizeof(EpubItem));
        if (!n)
            return -1;
        pkg->items = n;
        pkg->itemCap = cap;
    }
    EpubItem *it = &pkg->items[pkg->itemCount];
    it->id = dupStr(id);
    it->href = dupStr(href);
    it->media = dupStr(media ? media : "");
    it->props = dupStr(props ? props : "");
    if (!it->id || !it->href || !it->media || !it->props) {
        free(it->id);
        free(it->href);
        free(it->media);
        free(it->props);
        return -1;
    }
    pkg->itemCount++;
    return pkg->itemCount - 1;
}

static int epkgFindById(const EpubPkg *pkg, const char *id)
{
    if (!id || !id[0])
        return -1;
    for (int i = 0; i < pkg->itemCount; i++) {
        if (pkg->items[i].id && strcmp(pkg->items[i].id, id) == 0)
            return i;
    }
    return -1;
}

static int epkgFindByHref(const EpubPkg *pkg, const char *href)
{
    if (!href || !href[0])
        return -1;
    for (int i = 0; i < pkg->itemCount; i++) {
        if (pkg->items[i].href && strcmp(pkg->items[i].href, href) == 0)
            return i;
    }
    return -1;
}

static bool epkgAddSpine(EpubPkg *pkg, int itemIndex)
{
    if (itemIndex < 0)
        return false;
    if (pkg->spineCount >= pkg->spineCap) {
        int cap = pkg->spineCap ? pkg->spineCap * 2 : 32;
        int *n = (int *)realloc(pkg->spine, (size_t)cap * sizeof(int));
        if (!n)
            return false;
        pkg->spine = n;
        pkg->spineCap = cap;
    }
    pkg->spine[pkg->spineCount++] = itemIndex;
    return true;
}

/* ------------------------------------------------------------------------ */
/* container.xml -> OPF path                                                */
/* ------------------------------------------------------------------------ */

static bool epubFindOpfPath(ZipZip *z, char *out, size_t cap)
{
    size_t len = 0;
    uint8_t *data = zipRead(z, "META-INF/container.xml", &len);
    if (data) {
        size_t xlen = 0;
        char *xml = xmlDecodeAlloc(data, len, &xlen);
        free(data);
        if (xml) {
            const char *p = xml;
            const char *end = xml + xlen;
            XTag t;
            while (p < end) {
                const char *lt = (const char *)memchr(p, '<', (size_t)(end - p));
                if (!lt)
                    break;
                p = lt;
                if (!xmlNextTag(&p, end, &t)) {
                    if (p >= end)
                        break;
                    continue;
                }
                if (!t.closing && nameIs(&t, "rootfile")) {
                    char full[BOOK_PATH_MAX];
                    if (attrGetDecodedStr(&t, "full-path", false, full,
                                          sizeof(full))) {
                        docUrlDecode(full);
                        snprintf(out, cap, "%s", full);
                        free(xml);
                        return out[0] != 0;
                    }
                }
            }
            free(xml);
        }
    }
    /* fallback for slightly broken EPUBs */
    static const char *const kFallbacks[] = {"OEBPS/content.opf", "content.opf",
                                             "OPF/content.opf"};
    for (size_t i = 0; i < sizeof(kFallbacks) / sizeof(kFallbacks[0]); i++) {
        if (zipHas(z, kFallbacks[i])) {
            snprintf(out, cap, "%s", kFallbacks[i]);
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------------ */
/* OPF parsing                                                              */
/* ------------------------------------------------------------------------ */

static bool epubParseOpf(ZipZip *z, const char *opfPath, EpubPkg *pkg)
{
    size_t len = 0;
    uint8_t *data = zipRead(z, opfPath, &len);
    if (!data)
        return false;
    size_t xlen = 0;
    char *xml = xmlDecodeAlloc(data, len, &xlen);
    free(data);
    if (!xml)
        return false;

    char opfDir[BOOK_PATH_MAX];
    docPathDir(opfPath, opfDir, sizeof(opfDir));

    enum { SEC_NONE, SEC_METADATA, SEC_MANIFEST, SEC_SPINE, SEC_GUIDE } section =
        SEC_NONE;
    enum { COL_NONE, COL_TITLE, COL_CREATOR } collecting = COL_NONE;
    DocBuf text;
    if (!docBufInit(&text, 256, 4096)) {
        free(xml);
        return false;
    }
    char coverId[BOOK_CHAPTER_MAX];
    coverId[0] = 0;
    bool ok = true;

    const char *p = xml;
    const char *end = xml + xlen;
    while (p < end) {
        const char *lt = (const char *)memchr(p, '<', (size_t)(end - p));
        const char *textEnd = lt ? lt : end;
        if (collecting != COL_NONE && textEnd > p) {
            if (!appendDecoded(&text, p, (size_t)(textEnd - p))) {
                ok = false;
                break;
            }
        }
        if (!lt)
            break;
        p = lt;
        XTag t;
        if (!xmlNextTag(&p, end, &t)) {
                if (p >= end)
                    break;
                continue;
            }

        if (t.closing) {
            if (nameIs(&t, "metadata"))
                section = SEC_NONE;
            else if (nameIs(&t, "manifest"))
                section = SEC_NONE;
            else if (nameIs(&t, "spine"))
                section = SEC_NONE;
            else if (nameIs(&t, "guide"))
                section = SEC_NONE;
            else if (nameIs(&t, "title") && collecting == COL_TITLE) {
                if (text.data && pkg->title[0] == 0) {
                    if (!docBufAppendChar(&text, 0))
                        ok = false;
                    else
                        snprintf(pkg->title, sizeof(pkg->title), "%s", text.data);
                }
                collecting = COL_NONE;
            } else if (nameIs(&t, "creator") && collecting == COL_CREATOR) {
                if (text.data && pkg->author[0] == 0) {
                    if (!docBufAppendChar(&text, 0))
                        ok = false;
                    else
                        snprintf(pkg->author, sizeof(pkg->author), "%s",
                                 text.data);
                }
                collecting = COL_NONE;
            }
            continue;
        }

        if (nameIs(&t, "metadata")) {
            section = SEC_METADATA;
        } else if (nameIs(&t, "manifest")) {
            section = SEC_MANIFEST;
        } else if (nameIs(&t, "spine")) {
            section = SEC_SPINE;
            char toc[BOOK_CHAPTER_MAX];
            if (attrGetStr(&t, "toc", false, toc, sizeof(toc)))
                snprintf(pkg->ncxId, sizeof(pkg->ncxId), "%s", toc);
        } else if (nameIs(&t, "guide")) {
            section = SEC_GUIDE;
        } else if (section == SEC_METADATA) {
            if (nameIs(&t, "title")) {
                collecting = COL_TITLE;
                text.len = 0;
            } else if (nameIs(&t, "creator")) {
                collecting = COL_CREATOR;
                text.len = 0;
            } else if (nameIs(&t, "meta")) {
                char name[32];
                char content[BOOK_CHAPTER_MAX];
                if (attrGetStr(&t, "name", false, name, sizeof(name)) &&
                    strcmp(name, "cover") == 0 &&
                    attrGetDecodedStr(&t, "content", false, content,
                                      sizeof(content)))
                    snprintf(coverId, sizeof(coverId), "%s", content);
            }
        } else if (section == SEC_MANIFEST) {
            if (nameIs(&t, "item")) {
                char id[BOOK_CHAPTER_MAX], href[BOOK_PATH_MAX];
                char media[64], props[128];
                if (!attrGetStr(&t, "id", false, id, sizeof(id)))
                    continue;
                if (!attrGetDecodedStr(&t, "href", false, href, sizeof(href)))
                    continue;
                if (!attrGetStr(&t, "media-type", false, media, sizeof(media)))
                    media[0] = 0;
                if (!attrGetStr(&t, "properties", false, props, sizeof(props)))
                    props[0] = 0;
                char resolved[BOOK_PATH_MAX];
                if (!docPathJoin(resolved, sizeof(resolved), opfDir, href))
                    continue;
                int idx = epkgAddItem(pkg, id, resolved, media, props);
                if (idx >= 0 && valueHasToken(props, strlen(props), "cover-image"))
                    pkg->coverIndex = idx;
            }
        } else if (section == SEC_SPINE) {
            if (nameIs(&t, "itemref")) {
                char idref[BOOK_CHAPTER_MAX];
                if (!attrGetStr(&t, "idref", false, idref, sizeof(idref)))
                    continue;
                char linear[16];
                if (attrGetStr(&t, "linear", false, linear, sizeof(linear)) &&
                    strcmp(linear, "no") == 0)
                    continue;
                int idx = epkgFindById(pkg, idref);
                if (idx >= 0)
                    ok = epkgAddSpine(pkg, idx) && ok;
            }
        }
    }

    if (collecting != COL_NONE && text.data) {
        /* tolerate a missing closing tag */
        if (collecting == COL_TITLE && pkg->title[0] == 0) {
            if (docBufAppendChar(&text, 0))
                snprintf(pkg->title, sizeof(pkg->title), "%s", text.data);
        } else if (collecting == COL_CREATOR && pkg->author[0] == 0) {
            if (docBufAppendChar(&text, 0))
                snprintf(pkg->author, sizeof(pkg->author), "%s", text.data);
        }
    }
    docBufFree(&text);
    free(xml);

    if (!ok)
        return false;

    /* EPUB3 cover-image / legacy <meta name="cover"> */
    if (pkg->coverIndex < 0 && coverId[0]) {
        int idx = epkgFindById(pkg, coverId);
        if (idx >= 0)
            pkg->coverIndex = idx;
    }
    if (pkg->coverIndex < 0) {
        for (int i = 0; i < pkg->itemCount; i++) {
            const EpubItem *it = &pkg->items[i];
            if (it->props && strstr(it->props, "cover-image")) {
                pkg->coverIndex = i;
                break;
            }
        }
    }
    if (pkg->itemCount == 0)
        return false;
    return true;
}

/* ------------------------------------------------------------------------ */
/* XHTML -> text flow                                                       */
/* ------------------------------------------------------------------------ */

typedef struct {
    Book        *b;
    DocBuf      *out;
    ZipZip      *zip;
    char         baseDir[BOOK_PATH_MAX];
    bool         atLineStart;
    bool         pendingBlock;
    bool         pendingSpace;
    bool         headingPending;
    bool         anyText;
    bool         failed;
    uint32_t     lastCp;
} XhtmlCtx;

static bool xhAppendChar(XhtmlCtx *c, char ch)
{
    if (!docBufAppendChar(c->out, ch)) {
        c->failed = true;
        return false;
    }
    return true;
}

static bool xhAppendCodepoint(XhtmlCtx *c, uint32_t cp)
{
    if (!docBufAppendUtf8(c->out, cp)) {
        c->failed = true;
        return false;
    }
    return true;
}

static void xhNewline(XhtmlCtx *c)
{
    if (c->out->len > 0 && c->out->data[c->out->len - 1] != '\n') {
        if (!xhAppendChar(c, '\n'))
            return;
    }
    c->atLineStart = true;
    c->pendingSpace = false;
}

static void xhResolvePendingBefore(XhtmlCtx *c, uint32_t next)
{
    if (c->failed)
        return;
    if (c->pendingBlock) {
        c->pendingBlock = false;
        if (!c->atLineStart && c->out->len > 0)
            xhNewline(c);
    }
    if (c->pendingSpace) {
        c->pendingSpace = false;
        if (!c->atLineStart && c->out->len > 0 &&
            !(docIsCjk(c->lastCp) && docIsCjk(next)))
            xhAppendChar(c, ' ');
    }
    if (c->headingPending) {
        c->headingPending = false;
        if (c->atLineStart && !xhAppendChar(c, 0x01))
            return;
    }
    c->atLineStart = false;
}

static void xhEmitCodepoint(XhtmlCtx *c, uint32_t cp)
{
    if (c->failed)
        return;
    xhResolvePendingBefore(c, cp);
    if (c->failed)
        return;
    xhAppendCodepoint(c, cp);
    c->lastCp = cp;
    c->atLineStart = false;
    c->anyText = true;
}

static bool xhIsSpaceCp(uint32_t cp)
{
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' ||
           cp == 0x00A0 || cp == 0x3000 || cp == 0x2028 || cp == 0x2029;
}

static void xhEmitText(XhtmlCtx *c, const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && !c->failed) {
        if (s[i] == '&') {
            uint32_t cp;
            size_t used;
            if (decodeEntity(s + i, s + n, &used, &cp)) {
                if (xhIsSpaceCp(cp))
                    c->pendingSpace = true;
                else
                    xhEmitCodepoint(c, cp);
                i += used;
                continue;
            }
        }
        uint32_t cp;
        int l = docUtf8Decode(s + i, &cp);
        if (l <= 0)
            l = 1;
        if (xhIsSpaceCp(cp)) {
            c->pendingSpace = true;
        } else if (cp >= 0x20 && cp != 0x7F) {
            xhEmitCodepoint(c, cp);
        }
        i += (size_t)l;
    }
}

static void xhEmitImage(XhtmlCtx *c, const char *src)
{
    if (c->failed || !src || !src[0])
        return;
    char joined[BOOK_PATH_MAX];
    if (!docPathJoin(joined, sizeof(joined), c->baseDir, src))
        return;
    if (!zipHas(c->zip, joined))
        return;
    if (c->pendingBlock) {
        c->pendingBlock = false;
        if (!c->atLineStart && c->out->len > 0)
            xhNewline(c);
    }
    c->pendingSpace = false;
    if (c->headingPending) {
        c->headingPending = false;
        if (c->atLineStart && !xhAppendChar(c, 0x01))
            return;
    }
    if (!c->anyText && c->b->cover_image_index < 0)
        c->b->cover_image_index = c->b->image_count;
    if (!docAddImage(c->b, DOC_IMAGE_STORAGE_ZIP, joined))
        return;
    if (!xhAppendChar(c, 0x02))
        return;
    c->atLineStart = false;
    c->lastCp = 0;
}

static bool isBlockTag(const char *local, size_t n)
{
    static const char *const kBlocks[] = {
        "p",      "div",    "li",    "ul",     "ol",     "dl",    "dt",
        "dd",     "tr",     "td",    "th",     "table",  "thead", "tbody",
        "blockquote", "pre", "section", "article", "header", "footer",
        "aside",  "nav",    "figure", "figcaption", "main", "body", "html",
        "hr",     "center", "address", "hgroup", "fieldset", "form",
    };
    for (size_t i = 0; i < sizeof(kBlocks) / sizeof(kBlocks[0]); i++) {
        if (strlen(kBlocks[i]) == n && memcmp(kBlocks[i], local, n) == 0)
            return true;
    }
    return false;
}

static bool isHeadingTag(const char *local, size_t n)
{
    return n == 2 && local[0] == 'h' && local[1] >= '1' && local[1] <= '6';
}

static void xhSkipToClose(const char **pp, const char *end, const char *close)
{
    const char *q = findCi(*pp, end, close);
    if (!q) {
        *pp = end;
        return;
    }
    const char *gt = (const char *)memchr(q, '>', (size_t)(end - q));
    *pp = gt ? gt + 1 : end;
}

/* Process one tag; may advance *pp over skipped raw content. */
static void xhProcessTag(XhtmlCtx *c, const XTag *t, const char **pp,
                         const char *end)
{
    if (c->failed)
        return;
    size_t ln;
    const char *local = localName(t->name, t->nameLen, &ln);

    if (t->closing) {
        if (isHeadingTag(local, ln) || isBlockTag(local, ln))
            c->pendingBlock = true;
        return;
    }

    if (nameIs(t, "head")) {
        if (!t->selfClose)
            xhSkipToClose(pp, end, "</head");
        return;
    }
    if (nameIs(t, "script") || nameIs(t, "style") || nameIs(t, "template") ||
        nameIs(t, "iframe") || nameIs(t, "noscript")) {
        if (!t->selfClose) {
            char close[24];
            snprintf(close, sizeof(close), "</%.*s", (int)t->nameLen, t->name);
            xhSkipToClose(pp, end, close);
        }
        return;
    }
    if (nameIs(t, "rt")) {
        if (!t->selfClose)
            xhSkipToClose(pp, end, "</rt");
        return;
    }
    if (nameIs(t, "rp")) {
        if (!t->selfClose)
            xhSkipToClose(pp, end, "</rp");
        return;
    }
    if (nameIs(t, "title")) {
        if (!t->selfClose)
            xhSkipToClose(pp, end, "</title");
        return;
    }
    if (nameIs(t, "br")) {
        xhNewline(c);
        return;
    }
    if (nameIs(t, "img") || nameIs(t, "image")) {
        char src[BOOK_PATH_MAX];
        if (attrGetStr(t, "src", true, src, sizeof(src)) ||
            attrGetStr(t, "href", true, src, sizeof(src)))
            xhEmitImage(c, src);
        return;
    }
    if (isHeadingTag(local, ln)) {
        c->pendingBlock = true;
        c->headingPending = true;
        return;
    }
    if (isBlockTag(local, ln)) {
        c->pendingBlock = true;
        return;
    }
    /* inline tags: ignore */
}

static bool xhtmlToFlow(Book *b, const char *docPath, const char *xml,
                        size_t xlen, DocBuf *out)
{
    XhtmlCtx c;
    memset(&c, 0, sizeof(c));
    c.b = b;
    c.out = out;
    c.zip = b->zip;
    docPathDir(docPath, c.baseDir, sizeof(c.baseDir));
    c.atLineStart = out->len == 0 || out->data[out->len - 1] == '\n';
    c.lastCp = 0;

    const char *p = xml;
    const char *end = xml + xlen;
    while (p < end && !c.failed) {
        const char *lt = (const char *)memchr(p, '<', (size_t)(end - p));
        const char *textEnd = lt ? lt : end;
        if (textEnd > p)
            xhEmitText(&c, p, (size_t)(textEnd - p));
        if (!lt)
            break;
        p = lt;
        XTag t;
        if (!xmlNextTag(&p, end, &t)) {
                if (p >= end)
                    break;
                continue;
            }
        xhProcessTag(&c, &t, &p, end);
    }
    if (c.failed)
        return false;
    /* finalise the paragraph */
    if (out->len > 0 && out->data[out->len - 1] != '\n')
        xhNewline(&c);
    return !c.failed && !out->overflow;
}

/* ------------------------------------------------------------------------ */
/* chapters: NCX / nav.xhtml / fallback                                     */
/* ------------------------------------------------------------------------ */

static int spineDocPosition(const EpubPkg *pkg, const char *docDir,
                            const char *href)
{
    char resolved[BOOK_PATH_MAX];
    if (!docPathJoin(resolved, sizeof(resolved), docDir, href))
        return -1;
    int item = epkgFindByHref(pkg, resolved);
    if (item < 0)
        return -1;
    for (int i = 0; i < pkg->spineCount; i++) {
        if (pkg->spine[i] == item)
            return i;
    }
    return -1;
}

static void epubAddChapterAt(Book *b, const char *title, int spinePos,
                             const uint32_t *spineOffsets)
{
    if (spinePos < 0 || !title || !title[0])
        return;
    if (b->chapter_count >= BOOK_MAX_CHAPTERS)
        return;
    uint32_t off = spineOffsets[spinePos];
    if (b->chapter_count > 0 &&
        b->chapters[b->chapter_count - 1].text_offset == off)
        return; /* duplicate nav entry for the same spine document */
    docAddChapter(b, title, off);
}

static void epubParseNcx(Book *b, EpubPkg *pkg, ZipZip *z, int ncxIndex,
                         const uint32_t *spineOffsets)
{
    const EpubItem *item = &pkg->items[ncxIndex];
    size_t len = 0;
    uint8_t *data = zipRead(z, item->href, &len);
    if (!data)
        return;
    size_t xlen = 0;
    char *xml = xmlDecodeAlloc(data, len, &xlen);
    free(data);
    if (!xml)
        return;

    char docDir[BOOK_PATH_MAX];
    docPathDir(item->href, docDir, sizeof(docDir));

    DocBuf title;
    if (!docBufInit(&title, 256, BOOK_CHAPTER_MAX))
        return;
    bool inNavLabel = false;
    bool collecting = false;

    const char *p = xml;
    const char *end = xml + xlen;
    while (p < end && b->chapter_count < BOOK_MAX_CHAPTERS) {
        const char *lt = (const char *)memchr(p, '<', (size_t)(end - p));
        const char *textEnd = lt ? lt : end;
        if (collecting && textEnd > p) {
            if (!appendDecoded(&title, p, (size_t)(textEnd - p)))
                break;
        }
        if (!lt)
            break;
        p = lt;
        XTag t;
        if (!xmlNextTag(&p, end, &t)) {
                if (p >= end)
                    break;
                continue;
            }
        if (t.closing) {
            if (nameIs(&t, "text"))
                collecting = false;
            else if (nameIs(&t, "navLabel"))
                inNavLabel = false;
            continue;
        }
        if (nameIs(&t, "navPoint")) {
            title.len = 0;
            inNavLabel = false;
            collecting = false;
        } else if (nameIs(&t, "navLabel")) {
            inNavLabel = true;
        } else if (nameIs(&t, "text") && inNavLabel) {
            collecting = true;
            title.len = 0;
        } else if (nameIs(&t, "content")) {
            char src[BOOK_PATH_MAX];
            if (attrGetDecodedStr(&t, "src", false, src, sizeof(src))) {
                int pos = spineDocPosition(pkg, docDir, src);
                if (pos >= 0) {
                    char titleStr[BOOK_CHAPTER_MAX];
                    if (title.len > 0) {
                        size_t n = title.len;
                        if (n > sizeof(titleStr) - 1)
                            n = sizeof(titleStr) - 1;
                        memcpy(titleStr, title.data, n);
                        titleStr[n] = 0;
                    } else {
                        titleStr[0] = 0;
                    }
                    epubAddChapterAt(b, titleStr, pos, spineOffsets);
                }
            }
        }
    }
    docBufFree(&title);
    free(xml);
}

static void epubParseNav(Book *b, EpubPkg *pkg, ZipZip *z, int navIndex,
                         const uint32_t *spineOffsets)
{
    const EpubItem *item = &pkg->items[navIndex];
    size_t len = 0;
    uint8_t *data = zipRead(z, item->href, &len);
    if (!data)
        return;
    size_t xlen = 0;
    char *xml = xmlDecodeAlloc(data, len, &xlen);
    free(data);
    if (!xml)
        return;

    const char *end = xml + xlen;

    /* pass 1: is there a nav element explicitly marked as the toc? */
    bool hasTocNav = false;
    {
        const char *p = xml;
        XTag t;
        while (p < end) {
            const char *lt = (const char *)memchr(p, '<', (size_t)(end - p));
            if (!lt)
                break;
            p = lt;
            if (!xmlNextTag(&p, end, &t)) {
                    if (p >= end)
                        break;
                    continue;
                }
            if (!t.closing && nameIs(&t, "nav") &&
                (attrHasToken(&t, "epub:type", false, "toc") ||
                 attrHasToken(&t, "type", false, "toc") ||
                 attrHasToken(&t, "role", false, "doc-toc"))) {
                hasTocNav = true;
                break;
            }
        }
    }

    char docDir[BOOK_PATH_MAX];
    docPathDir(item->href, docDir, sizeof(docDir));

    DocBuf title;
    if (!docBufInit(&title, 256, BOOK_CHAPTER_MAX))
        return;

    bool inNav = false;
    bool navIsToc = false;
    bool firstNavSeen = false;
    bool collecting = false;
    char href[BOOK_PATH_MAX];
    href[0] = 0;

    const char *p = xml;
    while (p < end && b->chapter_count < BOOK_MAX_CHAPTERS) {
        const char *lt = (const char *)memchr(p, '<', (size_t)(end - p));
        const char *textEnd = lt ? lt : end;
        if (collecting && textEnd > p) {
            if (!appendDecoded(&title, p, (size_t)(textEnd - p)))
                break;
        }
        if (!lt)
            break;
        p = lt;
        XTag t;
        if (!xmlNextTag(&p, end, &t)) {
                if (p >= end)
                    break;
                continue;
            }
        if (t.closing) {
            if (nameIs(&t, "a") && collecting) {
                char titleStr[BOOK_CHAPTER_MAX];
                size_t n = title.len;
                if (n > sizeof(titleStr) - 1)
                    n = sizeof(titleStr) - 1;
                if (title.data)
                    memcpy(titleStr, title.data, n);
                titleStr[n] = 0;
                int pos = spineDocPosition(pkg, docDir, href);
                epubAddChapterAt(b, titleStr, pos, spineOffsets);
                collecting = false;
            } else if (nameIs(&t, "nav")) {
                inNav = false;
                navIsToc = false;
            }
            continue;
        }
        if (nameIs(&t, "nav")) {
            bool isToc = attrHasToken(&t, "epub:type", false, "toc") ||
                         attrHasToken(&t, "type", false, "toc") ||
                         attrHasToken(&t, "role", false, "doc-toc");
            if (!firstNavSeen) {
                firstNavSeen = true;
                navIsToc = isToc;
            } else {
                navIsToc = isToc;
            }
            inNav = true;
        } else if (nameIs(&t, "a") && inNav) {
            bool active = hasTocNav ? navIsToc : true;
            if (active &&
                attrGetDecodedStr(&t, "href", false, href, sizeof(href))) {
                title.len = 0;
                collecting = true;
            }
        }
    }
    docBufFree(&title);
    free(xml);
}

/* ======================================================================== */
/* shared package loading                                                   */
/* ======================================================================== */

/* Opens the zip, finds the OPF and parses it. Caller owns/frees the pkg. */
static bool epubLoadPackage(const char *path, ZipZip **outZip, EpubPkg *pkg)
{
    *outZip = NULL;
    epkgInit(pkg);
    ZipZip *z = zipOpen(path);
    if (!z)
        return false;
    char opfPath[BOOK_PATH_MAX];
    if (!epubFindOpfPath(z, opfPath, sizeof(opfPath)) ||
        !epubParseOpf(z, opfPath, pkg)) {
        zipClose(z);
        return false;
    }
    *outZip = z;
    return true;
}

/* ======================================================================== */
/* public entry points (used by doc.c / scan.c)                             */
/* ======================================================================== */

bool docEpubPeekMeta(const char *path, BookMeta *meta)
{
    ZipZip *z = NULL;
    EpubPkg pkg;
    if (!meta || !epubLoadPackage(path, &z, &pkg))
        return false;
    if (pkg.title[0])
        snprintf(meta->title, sizeof(meta->title), "%s", pkg.title);
    if (pkg.author[0])
        snprintf(meta->author, sizeof(meta->author), "%s", pkg.author);
    epkgFree(&pkg);
    zipClose(z);
    return true;
}

uint8_t *docEpubReadCoverFile(const char *path, size_t *out_size)
{
    ZipZip *z = NULL;
    EpubPkg pkg;
    if (out_size)
        *out_size = 0;
    if (!epubLoadPackage(path, &z, &pkg))
        return NULL;
    uint8_t *data = NULL;
    if (pkg.coverIndex >= 0 && pkg.coverIndex < pkg.itemCount)
        data = zipRead(z, pkg.items[pkg.coverIndex].href, out_size);
    epkgFree(&pkg);
    zipClose(z);
    return data;
}

bool docEpubOpen(Book *b)
{
    ZipZip *z = NULL;
    EpubPkg pkg;
    if (!epubLoadPackage(b->meta.path, &z, &pkg)) {
        docSetError("EPUB 结构错误");
        epkgFree(&pkg);
        return false;
    }
    b->zip = z;

    /* metadata fallbacks (scan normally filled these already) */
    if (!b->meta.title[0] && pkg.title[0])
        snprintf(b->meta.title, sizeof(b->meta.title), "%s", pkg.title);
    if (!b->meta.author[0] && pkg.author[0])
        snprintf(b->meta.author, sizeof(b->meta.author), "%s", pkg.author);

    if (pkg.coverIndex >= 0 && pkg.coverIndex < pkg.itemCount &&
        zipHas(b->zip, pkg.items[pkg.coverIndex].href)) {
        snprintf(b->cover_ref, sizeof(b->cover_ref), "%s",
                 pkg.items[pkg.coverIndex].href);
        b->cover_storage = DOC_IMAGE_STORAGE_ZIP;
    }

    if (pkg.spineCount <= 0) {
        docSetError("EPUB 无正文");
        epkgFree(&pkg);
        return false;
    }

    uint32_t *spineOffsets =
        (uint32_t *)calloc((size_t)pkg.spineCount, sizeof(uint32_t));
    if (!spineOffsets) {
        docSetError("内存不足");
        epkgFree(&pkg);
        return false;
    }

    DocBuf out;
    if (!docBufInit(&out, 64 * 1024, BOOK_TEXT_CAP_BYTES)) {
        docSetError("内存不足");
        free(spineOffsets);
        epkgFree(&pkg);
        return false;
    }

    bool ok = true;
    for (int i = 0; i < pkg.spineCount; i++) {
        const EpubItem *item = &pkg.items[pkg.spine[i]];
        spineOffsets[i] = (uint32_t)out.len;
        size_t len = 0;
        uint8_t *data = zipRead(b->zip, item->href, &len);
        if (!data) {
            printf("[doc] epub: missing spine document %s\n", item->href);
            continue;
        }
        size_t xlen = 0;
        char *xml = xmlDecodeAlloc(data, len, &xlen);
        free(data);
        if (!xml) {
            printf("[doc] epub: cannot decode %s\n", item->href);
            continue;
        }
        if (!xhtmlToFlow(b, item->href, xml, xlen, &out))
            ok = false;
        free(xml);
        if (!ok)
            break;
        if (out.len > 0 && out.data[out.len - 1] != '\n') {
            if (!docBufAppendChar(&out, '\n')) {
                ok = false;
                break;
            }
        }
        if (out.len >= BOOK_TEXT_CAP_BYTES || out.overflow) {
            docSetError("文件过大");
            ok = false;
            break;
        }
    }

    if (ok) {
        if (!docBufAppendChar(&out, 0) || out.overflow) {
            docSetError("文件过大");
            ok = false;
        } else {
            b->text = out.data;
            b->text_len = out.len - 1; /* NUL excluded */
            memset(&out, 0, sizeof(out)); /* ownership transferred */
        }
    }
    if (out.data)
        docBufFree(&out);
    if (!ok) {
        free(spineOffsets);
        epkgFree(&pkg);
        return false;
    }

    /* chapters */
    int ncxIndex = -1;
    if (pkg.ncxId[0])
        ncxIndex = epkgFindById(&pkg, pkg.ncxId);
    if (ncxIndex < 0) {
        for (int i = 0; i < pkg.itemCount; i++) {
            const EpubItem *it = &pkg.items[i];
            if (it->media &&
                (strstr(it->media, "dtbncx") ||
                 strstr(it->media, "x-dtbncx"))) {
                ncxIndex = i;
                break;
            }
        }
    }
    if (ncxIndex >= 0)
        epubParseNcx(b, &pkg, b->zip, ncxIndex, spineOffsets);

    if (b->chapter_count == 0) {
        for (int i = 0; i < pkg.itemCount; i++) {
            const EpubItem *it = &pkg.items[i];
            if (it->props && strstr(it->props, "nav")) {
                epubParseNav(b, &pkg, b->zip, i, spineOffsets);
                break;
            }
        }
    }

    if (b->chapter_count == 0) {
        for (int i = 0; i < pkg.spineCount && i < BOOK_MAX_CHAPTERS; i++) {
            const EpubItem *it = &pkg.items[pkg.spine[i]];
            docAddChapter(b, it->id ? it->id : "", spineOffsets[i]);
        }
    }

    free(spineOffsets);
    epkgFree(&pkg);
    printf("[doc] epub loaded: %u bytes, %d chapters, %d images\n",
           (unsigned)b->text_len, b->chapter_count, b->image_count);
    return true;
}
