/*
 * doc_mobi.c - MOBI (.mobi/.prc/.azw) books for BookShelf 3DS.
 *
 * Pipeline:
 *   PalmDB record table -> record 0 (PalmDOC header + MOBI header + EXTH)
 *   -> text records 1..N decompressed (PalmDOC LZ77 when compression == 2,
 *      stored when compression == 1) -> streaming HTML -> text flow.
 *
 * The flow uses exactly the same in-band encoding as EPUB/TXT (include/doc.h):
 *   '\n' paragraph break, 0x01 at a line start = heading, 0x02 = inline image.
 *
 * Images are NOT copied into RAM while opening: BookImageRef.storage =
 * DOC_IMAGE_STORAGE_MOBI and .ref = decimal PalmDB record number inside the
 * .mobi file; bookReadImage() -> docMobiReadImage() reads that record on
 * demand (used by the reader's image page preload and the shelf thumbnails).
 *
 * Deliberately unsupported (clear Chinese error via bookLastError, never a
 * crash): DRM/encrypted files, HUFF/CDIC compression (17480), KF8/AZW3-only
 * files (MOBI header file version >= 8) and unknown compression types.
 * Dual MOBI6+KF8 files open through their MOBI6 part (the KF8 part is ignored).
 *
 * Memory: only the PalmDB offset table (4 B/record, capped), record 0 (capped
 * at 1 MiB) plus one compressed + one decompressed text record (~64 KiB each)
 * are held while parsing; the text flow itself is capped at
 * BOOK_TEXT_CAP_BYTES exactly like TXT/EPUB. No per-frame allocations.
 */
#include "doc_priv.h"
#include "doc_mobi.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ======================================================================== */
/* limits                                                                   */
/* ======================================================================== */
#define MOBI_MAX_RECORDS      32768u            /* PalmDB record table cap   */
#define MOBI_MAX_REC0         (1024u * 1024u)   /* record 0 cap (PalmDOC+MOBI
                                                 * + EXTH + full name)      */
#define MOBI_MAX_TEXT_RECORD  (64u * 1024u)     /* decompressed record cap   */
#define MOBI_MAX_COMP_RECORD  (128u * 1024u)    /* compressed record cap     */
#define MOBI_MAX_HEAD_TITLE   120               /* heading codepoint cap     */

/* ======================================================================== */
/* big-endian helpers                                                       */
/* ======================================================================== */
static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* ======================================================================== */
/* PalmDB (PDB) container                                                   */
/* ======================================================================== */
#define MOBI_PDB_HEADER 78u

typedef struct {
    FILE     *f;
    uint32_t  num_records;
    uint32_t *offsets;        /* absolute file offsets, num_records entries */
    uint32_t  file_size;
} MobiPdb;

static void pdbClose(MobiPdb *p)
{
    if (!p)
        return;
    if (p->f)
        fclose(p->f);
    free(p->offsets);
    memset(p, 0, sizeof(*p));
}

/* Opens the PDB container and reads the record offset table. Validates the
 * table (monotonic, inside the file) so later reads can be unchecked. */
static bool pdbOpen(MobiPdb *p, const char *path)
{
    if (!p || !path || !path[0])
        return false;
    memset(p, 0, sizeof(*p));
    p->f = fopen(path, "rb");
    if (!p->f)
        return false;
    if (fseek(p->f, 0, SEEK_END) != 0)
        goto fail;
    long sz = ftell(p->f);
    if (sz < (long)MOBI_PDB_HEADER)
        goto fail;
    p->file_size = (uint32_t)sz;
    if (fseek(p->f, 0, SEEK_SET) != 0)
        goto fail;

    uint8_t hdr[MOBI_PDB_HEADER];
    if (fread(hdr, 1, sizeof(hdr), p->f) != sizeof(hdr))
        goto fail;
    uint32_t n = rd16(hdr + 76);
    if (n < 2 || n > MOBI_MAX_RECORDS)
        goto fail;
    uint8_t *tbl = (uint8_t *)malloc((size_t)n * 8u);
    if (!tbl)
        goto fail;
    if (fread(tbl, 1, (size_t)n * 8u, p->f) != (size_t)n * 8u) {
        free(tbl);
        goto fail;
    }
    p->offsets = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
    if (!p->offsets) {
        free(tbl);
        goto fail;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t off = rd32(tbl + (size_t)i * 8u);
        if (off >= p->file_size) {
            free(tbl);
            goto fail;
        }
        if (i > 0 && off < p->offsets[i - 1]) {
            free(tbl);
            goto fail;
        }
        p->offsets[i] = off;
    }
    free(tbl);
    p->num_records = n;
    return true;

fail:
    pdbClose(p);
    return false;
}

static uint32_t pdbRecordSize(const MobiPdb *p, uint32_t idx)
{
    if (idx >= p->num_records)
        return 0;
    uint32_t end = (idx + 1u < p->num_records) ? p->offsets[idx + 1u]
                                               : p->file_size;
    return end > p->offsets[idx] ? end - p->offsets[idx] : 0;
}

static bool pdbReadRecordInto(MobiPdb *p, uint32_t idx, uint8_t *buf,
                              size_t cap, size_t *out_len)
{
    if (out_len)
        *out_len = 0;
    if (!p || !buf || idx >= p->num_records)
        return false;
    uint32_t sz = pdbRecordSize(p, idx);
    if (sz > cap)
        return false;
    if (fseek(p->f, (long)p->offsets[idx], SEEK_SET) != 0)
        return false;
    if (sz > 0 && fread(buf, 1, sz, p->f) != sz)
        return false;
    if (out_len)
        *out_len = sz;
    return true;
}

static uint8_t *pdbReadRecordAlloc(MobiPdb *p, uint32_t idx, size_t *out_len,
                                   size_t cap)
{
    if (out_len)
        *out_len = 0;
    if (!p || idx >= p->num_records)
        return NULL;
    uint32_t sz = pdbRecordSize(p, idx);
    if (sz == 0 || sz > cap)
        return NULL;
    uint8_t *buf = (uint8_t *)malloc(sz);
    if (!buf)
        return NULL;
    if (fseek(p->f, (long)p->offsets[idx], SEEK_SET) != 0) {
        free(buf);
        return NULL;
    }
    if (fread(buf, 1, sz, p->f) != sz) {
        free(buf);
        return NULL;
    }
    if (out_len)
        *out_len = sz;
    return buf;
}

/* First bytes of a record are a JPEG or PNG signature? (cover detection) */
static bool pdbRecordIsImage(MobiPdb *p, uint32_t idx)
{
    if (!p || idx >= p->num_records)
        return false;
    uint32_t sz = pdbRecordSize(p, idx);
    if (sz < 8 || sz > DOC_MAX_IMAGE_BYTES)
        return false;
    uint8_t head[8];
    if (fseek(p->f, (long)p->offsets[idx], SEEK_SET) != 0)
        return false;
    if (fread(head, 1, sizeof(head), p->f) != sizeof(head))
        return false;
    if (head[0] == 0xFF && head[1] == 0xD8 && head[2] == 0xFF)
        return true;                                    /* JPEG */
    if (head[0] == 0x89 && head[1] == 0x50 && head[2] == 0x4E &&
        head[3] == 0x47)
        return true;                                    /* PNG  */
    return false;
}

/* ======================================================================== */
/* text encoding (MOBI: 65001 = UTF-8, everything else treated as CP1252)   */
/* ======================================================================== */
static uint32_t cp1252ToCp(uint8_t b)
{
    if (b < 0x80)
        return b;
    if (b < 0xA0) {
        /* 0x80..0x9F; 0xFFFD marks the five undefined CP1252 positions */
        static const uint16_t kMap[32] = {
            0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
            0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
            0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
            0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178,
        };
        return kMap[b - 0x80];
    }
    return b;
}

static void putCpTrunc(char *dst, size_t cap, size_t *o, uint32_t cp)
{
    char tmp[4];
    int n = docUtf8Encode(cp, tmp);
    if (n <= 0 || *o + (size_t)n > cap - 1)
        return;
    memcpy(dst + *o, tmp, (size_t)n);
    *o += (size_t)n;
}

/* Decodes a metadata string (EXTH / full name) to UTF-8, truncated on a
 * character boundary. Invalid bytes are dropped; cap includes the NUL. */
static void mobiDecodeToUtf8(uint32_t enc, const uint8_t *src, size_t n,
                             char *dst, size_t cap)
{
    if (!dst || cap == 0)
        return;
    dst[0] = 0;
    size_t o = 0;
    size_t i = 0;
    while (i < n) {
        uint32_t cp = 0;
        if (enc == 65001u) {
            uint8_t c = src[i];
            int need = 0;
            if (c < 0x80)
                need = 1;
            else if ((c & 0xE0) == 0xC0)
                need = 2;
            else if ((c & 0xF0) == 0xE0)
                need = 3;
            else if ((c & 0xF8) == 0xF0)
                need = 4;
            if (need == 0) {
                i++;             /* stray continuation / invalid lead byte */
                continue;
            }
            if (i + (size_t)need > n)
                break;           /* sequence cut by the field end          */
            int l = docUtf8Decode((const char *)(src + i), &cp);
            if (l <= 0)
                l = 1;
            i += (size_t)l;
        } else {
            cp = cp1252ToCp(src[i]);
            i++;
        }
        if (cp == 0 || cp == 0xFEFF)
            continue;
        if (cp < 0x20 && cp != '\t')
            continue;
        putCpTrunc(dst, cap, &o, cp);
    }
    dst[o] = 0;
}

static void trimAsciiTail(char *s)
{
    if (!s)
        return;
    size_t n = strlen(s);
    while (n > 0) {
        unsigned char c = (unsigned char)s[n - 1];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0)
            n--;
        else
            break;
    }
    s[n] = 0;
}

/* ======================================================================== */
/* MOBI header + EXTH                                                       */
/* ======================================================================== */
/* Field offsets relative to the start of the "MOBI" identifier (record 0
 * offset 16). Only the MOBI6/EXTH fields needed by a reader are read. */
#define MOBI_OFF_HDRLEN       0x04u   /* header length                       */
#define MOBI_OFF_ENCODING     0x0Cu   /* 65001 = UTF-8, 1252 = CP1252, ...   */
#define MOBI_OFF_VERSION      0x14u   /* 6 = MOBI6, 8 = KF8                   */
#define MOBI_OFF_NAME_OFF     0x44u   /* full name offset in record 0        */
#define MOBI_OFF_NAME_LEN     0x48u   /* full name length                    */
#define MOBI_OFF_FIRST_IMAGE  0x5Cu   /* first image record number           */
#define MOBI_OFF_EXTH_FLAGS   0x70u   /* bit 6 (0x40) = EXTH header present  */
#define MOBI_HDR_MIN          0x74u

typedef struct {
    uint16_t compression;      /* PalmDOC: 1 stored, 2 PalmDOC LZ77, 17480 HUFF */
    uint32_t text_length;      /* total decompressed text bytes               */
    uint16_t text_records;     /* text records (start at PDB record 1)        */
    uint16_t record_size;      /* decompressed record size (usually 4096)     */
    uint16_t encryption;       /* 0 = none, != 0 = DRM                        */
    uint32_t version;          /* MOBI file version: 6 = MOBI6, 8 = KF8       */
    uint32_t encoding;         /* text encoding (65001 UTF-8 / 1252 CP1252)   */
    uint32_t first_image;      /* absolute PDB record of image 0              */
    uint32_t exth_flags;
    char     title[BOOK_TITLE_MAX];
    char     author[BOOK_AUTHOR_MAX];
    int32_t  cover_offset;     /* EXTH 201, -1 = absent                       */
    int32_t  thumb_offset;     /* EXTH 202, -1 = absent                       */
} MobiHeader;

static void mobiExthParse(MobiHeader *h, const uint8_t *rec0, size_t len,
                          size_t exth_off)
{
    if (!h || exth_off + 12u > len)
        return;
    if (memcmp(rec0 + exth_off, "EXTH", 4) != 0)
        return;
    uint32_t exth_len = rd32(rec0 + exth_off + 4);
    uint32_t count = rd32(rec0 + exth_off + 8);
    size_t end = exth_off + (size_t)exth_len;
    if (end > len)
        end = len;
    size_t p = exth_off + 12u;
    for (uint32_t i = 0; i < count && p + 8u <= end; i++) {
        uint32_t type = rd32(rec0 + p);
        uint32_t rlen = rd32(rec0 + p + 4);
        if (rlen < 8u || (size_t)rlen > end - p)
            break;
        const uint8_t *data = rec0 + p + 8u;
        size_t dlen = (size_t)rlen - 8u;
        switch (type) {
        case 100:  /* author */
            if (!h->author[0] && dlen > 0)
                mobiDecodeToUtf8(h->encoding, data, dlen, h->author,
                                 sizeof(h->author));
            break;
        case 503:  /* updated title (overrides the full name) */
            if (dlen > 0)
                mobiDecodeToUtf8(h->encoding, data, dlen, h->title,
                                 sizeof(h->title));
            break;
        case 201:  /* cover offset (relative to first image record) */
            if (dlen >= 4)
                h->cover_offset = (int32_t)rd32(data);
            break;
        case 202:  /* thumbnail offset */
            if (dlen >= 4)
                h->thumb_offset = (int32_t)rd32(data);
            break;
        default:
            break;
        }
        p += (size_t)rlen;
    }
}

/* Reads record 0 and fills the PalmDOC/MOBI/EXTH metadata. */
static bool mobiHeaderParse(MobiPdb *pdb, MobiHeader *h)
{
    if (!pdb || !h)
        return false;
    memset(h, 0, sizeof(*h));
    h->cover_offset = -1;
    h->thumb_offset = -1;

    size_t len = 0;
    uint8_t *rec0 = pdbReadRecordAlloc(pdb, 0, &len, MOBI_MAX_REC0);
    if (!rec0)
        return false;
    bool ok = false;
    if (len >= 16u + MOBI_HDR_MIN && memcmp(rec0 + 16, "MOBI", 4) == 0) {
        h->compression = rd16(rec0);
        h->text_length = rd32(rec0 + 4);
        h->text_records = rd16(rec0 + 8);
        h->record_size = rd16(rec0 + 10);
        h->encryption = rd16(rec0 + 12);

        const uint8_t *m = rec0 + 16;
        uint32_t hdr_len = rd32(m + MOBI_OFF_HDRLEN);
        if (hdr_len >= MOBI_HDR_MIN && (size_t)hdr_len + 16u <= len) {
            h->encoding = rd32(m + MOBI_OFF_ENCODING);
            if (h->encoding == 0)
                h->encoding = 1252;
            h->version = rd32(m + MOBI_OFF_VERSION);
            h->first_image = rd32(m + MOBI_OFF_FIRST_IMAGE);
            h->exth_flags = rd32(m + MOBI_OFF_EXTH_FLAGS);
            if (h->first_image == 0 || h->first_image > pdb->num_records) {
                uint32_t fb = (uint32_t)h->text_records + 1u;
                if (fb > pdb->num_records)
                    fb = pdb->num_records;
                h->first_image = fb;
            }
            if (h->exth_flags & 0x40u)
                mobiExthParse(h, rec0, len, 16u + (size_t)hdr_len);

            uint32_t name_off = rd32(m + MOBI_OFF_NAME_OFF);
            uint32_t name_len = rd32(m + MOBI_OFF_NAME_LEN);
            if (!h->title[0] && name_len > 0 && name_off < len) {
                size_t avail = len - name_off;
                if ((size_t)name_len > avail)
                    name_len = (uint32_t)avail;
                if (name_len > 4096u)
                    name_len = 4096u;
                mobiDecodeToUtf8(h->encoding, rec0 + name_off, name_len,
                                 h->title, sizeof(h->title));
            }
            trimAsciiTail(h->title);
            trimAsciiTail(h->author);
            ok = true;
        }
    }
    free(rec0);
    return ok;
}

/* ======================================================================== */
/* PalmDOC LZ77 decompression (compression == 2)                            */
/* ======================================================================== */
/* Byte meaning (PalmDOC):
 *   0x00        literal NUL
 *   0x01..0x08  copy the next N (1..8) bytes literally
 *   0x09..0x7F  literal byte
 *   0x80..0xBF  two-byte LZ77 back-reference: distance = 11 bits,
 *               length = 3..10
 *   0xC0..0xFF  space followed by (byte ^ 0x80)
 * Returns the number of decompressed bytes; sets *truncated when the record
 * ended early (invalid code / input or output exhausted). Truncation is
 * harmless when it happens after text_length bytes (MOBI trailing entries). */
static int palmdocDecompress(const uint8_t *src, size_t n, uint8_t *dst,
                             size_t cap, bool *truncated)
{
    size_t i = 0;
    size_t o = 0;
    if (truncated)
        *truncated = false;
    while (i < n) {
        uint8_t b = src[i++];
        if (b >= 0x01u && b <= 0x08u) {
            if (i + (size_t)b > n || o + (size_t)b > cap) {
                if (truncated)
                    *truncated = true;
                break;
            }
            memcpy(dst + o, src + i, b);
            i += b;
            o += b;
        } else if (b <= 0x7Fu) {
            if (o >= cap) {
                if (truncated)
                    *truncated = true;
                break;
            }
            dst[o++] = b;
        } else if (b <= 0xBFu) {
            if (i >= n) {
                if (truncated)
                    *truncated = true;
                break;
            }
            uint16_t m = (uint16_t)(((uint16_t)b << 8) | src[i++]);
            uint32_t dist = (uint32_t)(m >> 3) & 0x7FFu;
            uint32_t len = (uint32_t)(m & 7u) + 3u;
            if (dist == 0 || dist > o || o + len > cap) {
                if (truncated)
                    *truncated = true;
                break;
            }
            for (uint32_t k = 0; k < len; k++) {
                dst[o] = dst[o - dist];
                o++;
            }
        } else {
            if (o + 2u > cap) {
                if (truncated)
                    *truncated = true;
                break;
            }
            dst[o++] = ' ';
            dst[o++] = (uint8_t)(b ^ 0x80u);
        }
    }
    return (int)o;
}

/* ======================================================================== */
/* streaming HTML -> text flow                                              */
/* ======================================================================== */
/* MOBI6 text is a byte stream of HTML split over independent text records.
 * Tags/entities/comments may span record boundaries, so the scanner keeps a
 * small resumable state instead of buffering the whole HTML. UTF-8 sequences
 * may also be cut by a record boundary; those bytes are carried over. */

typedef enum {
    MH_TEXT = 0,
    MH_TAG,
    MH_ENTITY,
    MH_COMMENT,
} MhMode;

typedef struct {
    Book     *b;
    DocBuf   *out;
    MobiPdb  *pdb;
    uint32_t  enc;
    uint32_t  firstImage;
    uint32_t  numRecords;

    MhMode    mode;
    char      tag[512];
    uint16_t  tagLen;
    bool      tagDrop;
    char      ent[24];
    uint16_t  entLen;
    char      last2[2];

    bool      skipRaw;                 /* inside <script>/<style>/<head>... */
    char      skipTag[16];
    uint8_t   skipIdx;

    uint8_t   carry[4];                /* UTF-8 bytes split over records    */
    uint8_t   carryLen;
    uint8_t   carryNeed;

    bool      atLineStart;
    bool      pendingBlock;
    bool      pendingSpace;
    bool      headingPending;
    bool      anyText;
    bool      failed;
    uint32_t  lastCp;

    bool      inHeading;
    char      headTitle[BOOK_CHAPTER_MAX];
    size_t    headLen;
    int       headCp;
    uint32_t  headOffset;              /* 0xFFFFFFFF = not started yet      */
} MobiHtml;

static bool mhPutByte(MobiHtml *c, uint8_t b)
{
    if (!docBufAppendChar(c->out, (char)b)) {
        c->failed = true;
        return false;
    }
    return true;
}

static bool mhPutCp(MobiHtml *c, uint32_t cp)
{
    if (!docBufAppendUtf8(c->out, cp)) {
        c->failed = true;
        return false;
    }
    return true;
}

static void mhNewline(MobiHtml *c)
{
    if (c->failed)
        return;
    if (c->out->len > 0 && c->out->data[c->out->len - 1] != '\n') {
        if (!mhPutByte(c, '\n'))
            return;
    }
    c->atLineStart = true;
    c->pendingSpace = false;
}

static bool mhIsSpaceCp(uint32_t cp)
{
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' ||
           cp == 0x00A0 || cp == 0x3000 || cp == 0x2028 || cp == 0x2029;
}

/* Resolve pending block/space/heading markers before emitting `next`. */
static void mhResolveBefore(MobiHtml *c, uint32_t next)
{
    if (c->failed)
        return;
    if (c->pendingBlock) {
        c->pendingBlock = false;
        if (!c->atLineStart && c->out->len > 0)
            mhNewline(c);
        if (c->failed)
            return;
    }
    if (c->pendingSpace) {
        c->pendingSpace = false;
        /* Headings keep their explicit spaces even between two CJK glyphs
         * ("第一章 星空之约") so the displayed heading matches the chapter
         * title; body text uses the EPUB rule (no space between CJK pairs). */
        if (!c->atLineStart && c->out->len > 0 &&
            (c->inHeading ||
             !(docIsCjk(c->lastCp) && docIsCjk(next)))) {
            if (!mhPutByte(c, ' '))
                return;
        }
    }
    if (c->headingPending) {
        c->headingPending = false;
        if (c->inHeading)
            c->headOffset = (uint32_t)c->out->len;
        if (c->atLineStart) {
            if (!mhPutByte(c, 0x01))
                return;
        }
    }
    c->atLineStart = false;
}

static void mhEmitCp(MobiHtml *c, uint32_t cp)
{
    if (c->failed)
        return;
    if (mhIsSpaceCp(cp)) {
        c->pendingSpace = true;
        /* keep single spaces inside heading titles ("第一章 星空之约") */
        if (c->inHeading && c->headCp < MOBI_MAX_HEAD_TITLE && c->headLen > 0 &&
            c->headTitle[c->headLen - 1] != ' ' &&
            c->headLen + 1u < sizeof(c->headTitle))
            c->headTitle[c->headLen++] = ' ';
        return;
    }
    if (cp < 0x20 || cp == 0x7F)
        return;                     /* drop other C0 control bytes */
    mhResolveBefore(c, cp);
    if (c->failed)
        return;
    if (!mhPutCp(c, cp))
        return;
    c->lastCp = cp;
    c->atLineStart = false;
    c->anyText = true;
    if (c->inHeading && c->headCp < MOBI_MAX_HEAD_TITLE) {
        char tmp[4];
        int n = docUtf8Encode(cp, tmp);
        if (n > 0 && c->headLen + (size_t)n < sizeof(c->headTitle)) {
            memcpy(c->headTitle + c->headLen, tmp, (size_t)n);
            c->headLen += (size_t)n;
            c->headCp++;
        }
    }
}

static void mhTextCp(MobiHtml *c, uint32_t cp)
{
    if (cp == 0xFEFF)
        return;                     /* stray BOM */
    mhEmitCp(c, cp);
}

/* ---- entities ----------------------------------------------------------- */
static bool mhDecodeEntity(const char *name, uint32_t *cp)
{
    if (!name || !name[0])
        return false;
    if (name[0] == '#') {
        uint32_t v = 0;
        bool any = false;
        if (name[1] == 'x' || name[1] == 'X') {
            for (const char *p = name + 2; *p; p++) {
                if (!isxdigit((unsigned char)*p))
                    return false;
                char c = (char)tolower((unsigned char)*p);
                v = v * 16u + (uint32_t)(isdigit((unsigned char)c)
                                              ? c - '0'
                                              : c - 'a' + 10);
                if (v > 0x10FFFFu)
                    return false;
                any = true;
            }
        } else {
            for (const char *p = name + 1; *p; p++) {
                if (!isdigit((unsigned char)*p))
                    return false;
                v = v * 10u + (uint32_t)(*p - '0');
                if (v > 0x10FFFFu)
                    return false;
                any = true;
            }
        }
        if (!any)
            return false;
        if (v == 0 || v > 0x10FFFFu || (v >= 0xD800 && v <= 0xDFFF))
            v = 0xFFFD;
        if (v < 0x20 && v != '\t' && v != '\n' && v != '\r')
            v = ' ';
        *cp = v;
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
        {"emsp", 0x2003},      {"ensp", 0x2002},     {"laquo", 0x00AB},
        {"raquo", 0x00BB},     {"times", 0x00D7},    {"divide", 0x00F7},
        {"deg", 0x00B0},       {"plusmn", 0x00B1},   {"sect", 0x00A7},
        {"para", 0x00B6},      {"prime", 0x2032},    {"larr", 0x2190},
        {"rarr", 0x2192},      {"uarr", 0x2191},     {"darr", 0x2193},
        {"harr", 0x2194},      {"hearts", 0x2665},   {"spades", 0x2660},
        {"clubs", 0x2663},     {"diams", 0x2666},
    };
    for (size_t i = 0; i < sizeof(kEntities) / sizeof(kEntities[0]); i++) {
        if (strcmp(name, kEntities[i].name) == 0) {
            *cp = kEntities[i].cp;
            return true;
        }
    }
    return false;
}

/* ---- tag helper predicates --------------------------------------------- */
static const char *mhLocalName(const char *name, size_t *outLen)
{
    const char *colon = strchr(name, ':');
    if (colon) {
        *outLen = strlen(colon + 1);
        return colon + 1;
    }
    *outLen = strlen(name);
    return name;
}

static bool mhIsHeadingName(const char *name)
{
    size_t n;
    const char *local = mhLocalName(name, &n);
    return n == 2 && local[0] == 'h' && local[1] >= '1' && local[1] <= '6';
}

static bool mhIsBlockName(const char *name)
{
    static const char *const kBlocks[] = {
        "p",        "div",      "li",     "ul",      "ol",     "dl",
        "dt",       "dd",       "tr",     "td",      "th",     "table",
        "thead",    "tbody",    "tfoot",  "blockquote", "pre", "section",
        "article",  "header",   "footer", "aside",   "nav",    "figure",
        "figcaption", "main",   "body",   "html",    "hr",     "center",
        "address",  "hgroup",   "fieldset", "form",  "pagebreak", "mbp",
        "guide",    "title",
    };
    size_t n;
    const char *local = mhLocalName(name, &n);
    for (size_t i = 0; i < sizeof(kBlocks) / sizeof(kBlocks[0]); i++) {
        if (strlen(kBlocks[i]) == n && memcmp(kBlocks[i], local, n) == 0)
            return true;
    }
    return false;
}

static bool mhIsSkipName(const char *name)
{
    static const char *const kSkip[] = {
        "head", "script", "style", "title", "iframe", "noscript", "template",
    };
    size_t n;
    const char *local = mhLocalName(name, &n);
    for (size_t i = 0; i < sizeof(kSkip) / sizeof(kSkip[0]); i++) {
        if (strlen(kSkip[i]) == n && memcmp(kSkip[i], local, n) == 0)
            return true;
    }
    return false;
}

/* Lower-cased tag name from the accumulated tag buffer (no '<'). */
static bool mhTagName(const MobiHtml *c, char *name, size_t cap, bool *closing)
{
    size_t i = 0;
    size_t o = 0;
    *closing = false;
    if (i < c->tagLen && c->tag[i] == '/') {
        *closing = true;
        i++;
    }
    while (i < c->tagLen) {
        char ch = c->tag[i];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '/')
            break;
        if (o + 1u < cap)
            name[o++] = (char)tolower((unsigned char)ch);
        i++;
    }
    name[o] = 0;
    return o > 0;
}

/* Finds a numeric attribute (e.g. recindex="00017"). */
static bool mhFindAttrInt(const MobiHtml *c, const char *want, uint32_t *out)
{
    size_t wl = strlen(want);
    if (wl == 0 || c->tagLen < wl)
        return false;
    for (size_t i = 0; i + wl <= c->tagLen; i++) {
        size_t k = 0;
        while (k < wl &&
               tolower((unsigned char)c->tag[i + k]) ==
                   tolower((unsigned char)want[k]))
            k++;
        if (k != wl)
            continue;
        size_t j = i + wl;
        while (j < c->tagLen && isspace((unsigned char)c->tag[j]))
            j++;
        if (j >= c->tagLen || c->tag[j] != '=')
            continue;
        j++;
        while (j < c->tagLen && isspace((unsigned char)c->tag[j]))
            j++;
        if (j < c->tagLen && (c->tag[j] == '"' || c->tag[j] == '\''))
            j++;
        uint32_t v = 0;
        bool any = false;
        while (j < c->tagLen && isdigit((unsigned char)c->tag[j])) {
            v = v * 10u + (uint32_t)(c->tag[j] - '0');
            any = true;
            j++;
            if (v > 1000000u)
                return false;
        }
        if (any) {
            *out = v;
            return true;
        }
    }
    return false;
}

/* ---- image emission ----------------------------------------------------- */
/* recindex is an offset from the first image record. Files in the wild use a
 * 0-based offset (EXTH 201 cover uses the same base); a few 1-based files
 * exist, so when the 0-based record is not an image the 1-based one is tried.
 * Returns 0xFFFFFFFF when the reference cannot be resolved. */
static uint32_t mhResolveImage(MobiHtml *c, uint32_t recindex)
{
    if (c->numRecords == 0 || c->firstImage > c->numRecords)
        return 0xFFFFFFFFu;
    if (recindex > c->numRecords - c->firstImage)
        return 0xFFFFFFFFu;
    uint32_t a = c->firstImage + recindex;
    if (a < c->numRecords && pdbRecordIsImage(c->pdb, a))
        return a;
    if (recindex > 0) {
        uint32_t b = c->firstImage + recindex - 1u;
        if (b >= c->firstImage && b < c->numRecords &&
            pdbRecordIsImage(c->pdb, b))
            return b;
    }
    if (a < c->numRecords)
        return a;                   /* trust the offset even if not an image */
    return 0xFFFFFFFFu;
}

static void mhAddImage(MobiHtml *c, uint32_t recindex)
{
    if (c->failed)
        return;
    uint32_t rec = mhResolveImage(c, recindex);
    if (rec == 0xFFFFFFFFu)
        return;
    if (c->b->image_count >= BOOK_MAX_IMAGES)
        return;                     /* keep 0x02 markers and refs in sync */
    char ref[16];
    snprintf(ref, sizeof(ref), "%u", (unsigned)rec);
    if (!docAddImage(c->b, DOC_IMAGE_STORAGE_MOBI, ref)) {
        c->failed = true;
        return;
    }
    if (c->pendingBlock) {
        c->pendingBlock = false;
        if (!c->atLineStart && c->out->len > 0)
            mhNewline(c);
        if (c->failed)
            return;
    }
    c->pendingSpace = false;
    if (c->headingPending) {
        c->headingPending = false;
        if (c->inHeading)
            c->headOffset = (uint32_t)c->out->len;
        if (c->atLineStart) {
            if (!mhPutByte(c, 0x01))
                return;
        }
    }
    if (!mhPutByte(c, 0x02))
        return;
    c->atLineStart = false;
    c->lastCp = 0;
    c->anyText = true;
}

/* ---- headings ----------------------------------------------------------- */
static void mhFinishHeading(MobiHtml *c)
{
    if (!c->inHeading)
        return;
    c->inHeading = false;
    c->headingPending = false;
    while (c->headLen > 0 && c->headTitle[c->headLen - 1] == ' ')
        c->headLen--;
    if (c->headLen > 0 && c->headOffset != 0xFFFFFFFFu) {
        char title[BOOK_CHAPTER_MAX];
        size_t n = c->headLen;
        if (n >= sizeof(title))
            n = sizeof(title) - 1;
        memcpy(title, c->headTitle, n);
        title[n] = 0;
        docAddChapter(c->b, title, c->headOffset);
    }
    c->pendingBlock = true;         /* paragraph break after the heading */
}

/* ---- tag completion ----------------------------------------------------- */
static void mhFinishTag(MobiHtml *c)
{
    char name[32];
    bool closing = false;
    if (c->failed || c->tagDrop || c->tagLen == 0)
        return;
    if (!mhTagName(c, name, sizeof(name), &closing))
        return;
    if (c->skipRaw) {
        if (closing && strcmp(name, c->skipTag) == 0)
            c->skipRaw = false;
        return;
    }
    if (closing) {
        if (mhIsHeadingName(name))
            mhFinishHeading(c);
        else if (mhIsBlockName(name))
            c->pendingBlock = true;
        return;
    }
    if (mhIsSkipName(name)) {
        snprintf(c->skipTag, sizeof(c->skipTag), "%s", name);
        c->skipRaw = true;
        c->skipIdx = 0;
        return;
    }
    if (strcmp(name, "br") == 0) {
        mhNewline(c);
        return;
    }
    if (strcmp(name, "img") == 0 || strcmp(name, "image") == 0) {
        uint32_t recindex = 0;
        if (mhFindAttrInt(c, "recindex", &recindex))
            mhAddImage(c, recindex);
        return;
    }
    if (mhIsHeadingName(name)) {
        c->pendingBlock = true;
        c->headingPending = true;
        c->inHeading = true;
        c->headLen = 0;
        c->headCp = 0;
        c->headOffset = 0xFFFFFFFFu;
        return;
    }
    if (mhIsBlockName(name))
        c->pendingBlock = true;
    /* inline tags are ignored */
}

/* ---- raw <script>/<style>/<head> skipping ------------------------------- */
static void mhSkipRawByte(MobiHtml *c, uint8_t b)
{
    size_t tl = strlen(c->skipTag);
    if (c->skipIdx == 0) {
        if (b == '<')
            c->skipIdx = 1;
        return;
    }
    if (c->skipIdx == 1) {
        if (b == '/')
            c->skipIdx = 2;
        else
            c->skipIdx = (b == '<') ? 1 : 0;
        return;
    }
    size_t k = (size_t)c->skipIdx - 2u;
    if (k >= tl) {
        c->skipIdx = 0;
        return;
    }
    if (tolower((unsigned char)b) == (unsigned char)c->skipTag[k]) {
        c->skipIdx++;
        if ((size_t)c->skipIdx >= tl + 2u) {
            /* closing tag found: resume in TAG mode so its '>' is consumed */
            c->skipRaw = false;
            c->skipIdx = 0;
            c->mode = MH_TAG;
            c->tagLen = 0;
            c->tagDrop = false;
        }
        return;
    }
    c->skipIdx = (b == '<') ? 1 : 0;
}

/* ---- text bytes and UTF-8 carry ---------------------------------------- */
static void mhTextByte(MobiHtml *c, uint8_t b)
{
    if (c->failed)
        return;
    if (c->enc == 65001u) {
        if (c->carryLen == 0) {
            if (b < 0x80u) {
                mhTextCp(c, b);
                return;
            }
            if (b >= 0xC2u && b <= 0xDFu) {
                c->carry[0] = b;
                c->carryLen = 1;
                c->carryNeed = 2;
                return;
            }
            if (b >= 0xE0u && b <= 0xEFu) {
                c->carry[0] = b;
                c->carryLen = 1;
                c->carryNeed = 3;
                return;
            }
            if (b >= 0xF0u && b <= 0xF4u) {
                c->carry[0] = b;
                c->carryLen = 1;
                c->carryNeed = 4;
                return;
            }
            mhTextCp(c, 0xFFFD);
            return;
        }
        if ((b & 0xC0u) != 0x80u) {
            c->carryLen = 0;
            mhTextCp(c, 0xFFFD);
            mhTextByte(c, b);       /* reprocess as a fresh lead byte */
            return;
        }
        c->carry[c->carryLen++] = b;
        if (c->carryLen < c->carryNeed)
            return;
        uint32_t cp = 0;
        (void)docUtf8Decode((const char *)c->carry, &cp);
        c->carryLen = 0;
        mhTextCp(c, cp);
    } else {
        mhTextCp(c, cp1252ToCp(b));
    }
}

static void mhFlushEntityRaw(MobiHtml *c)
{
    mhTextCp(c, '&');
    for (uint16_t i = 0; i < c->entLen && !c->failed; i++)
        mhTextCp(c, (unsigned char)c->ent[i]);
    c->entLen = 0;
}

static void mhTextModeByte(MobiHtml *c, uint8_t b)
{
    if (c->skipRaw) {
        mhSkipRawByte(c, b);
        return;
    }
    if (b == '<') {
        c->mode = MH_TAG;
        c->tagLen = 0;
        c->tagDrop = false;
        return;
    }
    if (b == '&') {
        c->mode = MH_ENTITY;
        c->entLen = 0;
        return;
    }
    mhTextByte(c, b);
}

/* Consumes one decompressed text record (state survives across calls). */
static void mhFeedBytes(MobiHtml *c, const uint8_t *data, size_t n)
{
    for (size_t i = 0; i < n && !c->failed; i++) {
        const uint8_t b = data[i];
        switch (c->mode) {
        case MH_COMMENT:
            if (b == '>' && c->last2[0] == '-' && c->last2[1] == '-') {
                c->mode = MH_TEXT;
                c->last2[0] = c->last2[1] = 0;
            } else {
                c->last2[0] = c->last2[1];
                c->last2[1] = (char)b;
            }
            break;
        case MH_ENTITY:
            if (b == ';') {
                char name[24];
                size_t nlen = c->entLen < sizeof(name) - 1 ? c->entLen
                                                          : sizeof(name) - 1;
                memcpy(name, c->ent, nlen);
                name[nlen] = 0;
                uint32_t cp = 0;
                if (nlen > 0 && mhDecodeEntity(name, &cp))
                    mhTextCp(c, cp);
                else
                    mhFlushEntityRaw(c);
                c->entLen = 0;
                c->mode = MH_TEXT;
            } else if (c->entLen + 1u < sizeof(c->ent) &&
                       (isalnum((unsigned char)b) || b == '#')) {
                c->ent[c->entLen++] = (char)b;
            } else {
                mhFlushEntityRaw(c);
                c->mode = MH_TEXT;
                mhTextModeByte(c, b);
            }
            break;
        case MH_TAG:
            if (b == '>') {
                mhFinishTag(c);
                c->mode = MH_TEXT;
                c->tagLen = 0;
                c->tagDrop = false;
            } else if (c->tagLen < sizeof(c->tag) - 1) {
                c->tag[c->tagLen++] = (char)b;
                if (c->tagLen == 3 && c->tag[0] == '!' && c->tag[1] == '-' &&
                    c->tag[2] == '-') {
                    c->mode = MH_COMMENT;
                    c->tagLen = 0;
                    c->last2[0] = c->last2[1] = 0;
                }
            } else {
                c->tagDrop = true;
            }
            break;
        default:                    /* MH_TEXT */
            mhTextModeByte(c, b);
            break;
        }
    }
}

/* ======================================================================== */
/* text record loop                                                         */
/* ======================================================================== */
static bool mobiTextParse(Book *b, MobiPdb *pdb, const MobiHeader *h)
{
    uint32_t text_recs = h->text_records;
    if (text_recs == 0 || pdb->num_records < 2) {
        docSetError("MOBI 无正文");
        return false;
    }
    if (text_recs > pdb->num_records - 1u)
        text_recs = pdb->num_records - 1u;
    /* defensive: text records end before the first image record */
    if (h->first_image > 1u && text_recs > h->first_image - 1u)
        text_recs = h->first_image - 1u;
    if (text_recs == 0) {
        docSetError("MOBI 无正文");
        return false;
    }

    size_t rec_cap = h->record_size;
    if (rec_cap == 0)
        rec_cap = 4096;
    if (rec_cap > MOBI_MAX_TEXT_RECORD)
        rec_cap = MOBI_MAX_TEXT_RECORD;
    size_t comp_cap = rec_cap * 2u + 64u;
    if (comp_cap > MOBI_MAX_COMP_RECORD)
        comp_cap = MOBI_MAX_COMP_RECORD;

    uint8_t *plain = (uint8_t *)malloc(rec_cap);
    uint8_t *comp = (uint8_t *)malloc(comp_cap);
    DocBuf out;
    memset(&out, 0, sizeof(out));
    if (!plain || !comp) {
        free(plain);
        free(comp);
        docSetError("内存不足");
        return false;
    }
    if (!docBufInit(&out, 64u * 1024u, BOOK_TEXT_CAP_BYTES)) {
        free(plain);
        free(comp);
        docSetError("内存不足");
        return false;
    }

    MobiHtml st;
    memset(&st, 0, sizeof(st));
    st.b = b;
    st.out = &out;
    st.pdb = pdb;
    st.enc = h->encoding;
    st.firstImage = h->first_image;
    st.numRecords = pdb->num_records;
    st.atLineStart = true;
    st.headOffset = 0xFFFFFFFFu;

    uint32_t remaining = h->text_length;
    bool ok = true;
    for (uint32_t i = 1; i <= text_recs && remaining > 0 && ok; i++) {
        size_t clen = 0;
        if (!pdbReadRecordInto(pdb, i, comp, comp_cap, &clen)) {
            docSetError("MOBI 文本损坏");
            ok = false;
            break;
        }
        size_t produced = 0;
        bool trunc = false;
        if (h->compression == 1u) {
            /* v1.7.2: records from KindleGen/Calibre carry MOBI trailing
             * entries (multibyte carry bytes at the start + extra-data
             * entries at the end, 5-7 bytes in the wild), so the PDB record
             * is longer than record_size. The text chunk is always the first
             * record_size bytes (for the last record: the remaining text); the
             * trailing entries are metadata, NOT corruption. */
            produced = clen < rec_cap ? clen : rec_cap;
            if (produced > 0)
                memcpy(plain, comp, produced);
        } else {
            int got = palmdocDecompress(comp, clen, plain, rec_cap, &trunc);
            produced = (got > 0) ? (size_t)got : 0;
            /* trailing data entries after the PalmDOC stream are normal too */
            if (trunc && produced == rec_cap)
                trunc = false;
        }
        size_t feed = produced < remaining ? produced : (size_t)remaining;
        if (feed > 0)
            mhFeedBytes(&st, plain, feed);
        remaining -= (uint32_t)feed;
        if (st.failed) {
            ok = false;
            break;
        }
        if (trunc && remaining > 0 && i < text_recs) {
            /* a record cut short while more text is expected = corrupt file */
            docSetError("MOBI 文本损坏");
            ok = false;
        }
    }
    free(plain);
    free(comp);

    if (ok && !st.failed && !out.overflow) {
        if (st.carryLen > 0) {          /* UTF-8 sequence cut by EOF */
            st.carryLen = 0;
            mhTextCp(&st, 0xFFFD);
        }
        if (out.len > 0 && out.data[out.len - 1] != '\n')
            mhNewline(&st);
        if (out.len == 0) {
            docSetError("MOBI 无正文");
            ok = false;
        } else if (st.failed) {
            docSetError("内存不足");
            ok = false;
        } else if (!docBufAppendChar(&out, 0) || out.overflow) {
            docSetError("文件过大");
            ok = false;
        }
    } else if (ok) {
        docSetError(out.overflow ? "文件过大" : "内存不足");
        ok = false;
    }

    if (ok) {
        b->text = out.data;
        b->text_len = out.len - 1;      /* NUL excluded */
        memset(&out, 0, sizeof(out));   /* ownership transferred */
    }
    if (out.data)
        docBufFree(&out);
    if (!ok)
        return false;
    if (remaining > 0) {
        printf("[doc] mobi: text shorter than header says (%u bytes missing)\n",
               (unsigned)remaining);
    }
    printf("[doc] mobi loaded: %u bytes, %d chapters, %d images, comp=%u enc=%u\n",
           (unsigned)b->text_len, b->chapter_count, b->image_count,
           (unsigned)h->compression, (unsigned)h->encoding);
    return true;
}

/* ======================================================================== */
/* cover selection                                                          */
/* ======================================================================== */
static int mobiPickCoverRecord(MobiPdb *pdb, const MobiHeader *h)
{
    if (h->cover_offset >= 0) {
        uint64_t rec = (uint64_t)h->first_image + (uint64_t)h->cover_offset;
        if (rec < pdb->num_records && pdbRecordIsImage(pdb, (uint32_t)rec))
            return (int)rec;
    }
    if (h->thumb_offset >= 0) {
        uint64_t rec = (uint64_t)h->first_image + (uint64_t)h->thumb_offset;
        if (rec < pdb->num_records && pdbRecordIsImage(pdb, (uint32_t)rec))
            return (int)rec;
    }
    /* fallback: first image record (scan a bounded prefix for the magic) */
    uint32_t start = h->first_image;
    uint32_t scan = pdb->num_records > start ? pdb->num_records - start : 0;
    if (scan > 64u)
        scan = 64u;
    for (uint32_t k = 0; k < scan; k++) {
        if (pdbRecordIsImage(pdb, start + k))
            return (int)(start + k);
    }
    return -1;
}

/* ======================================================================== */
/* public entry points (doc.c / scan.c)                                     */
/* ======================================================================== */
bool docMobiOpen(Book *b)
{
    if (!b)
        return false;
    MobiPdb pdb;
    if (!pdbOpen(&pdb, b->meta.path)) {
        docSetError("MOBI 结构错误");
        return false;
    }
    MobiHeader h;
    if (!mobiHeaderParse(&pdb, &h)) {
        pdbClose(&pdb);
        docSetError("MOBI 结构错误");
        return false;
    }
    if (h.encryption != 0) {
        pdbClose(&pdb);
        docSetError("MOBI 有 DRM 加密，无法打开");
        return false;
    }
    if (h.version >= 8) {
        pdbClose(&pdb);
        docSetError("MOBI 为 KF8/AZW3 格式，暂不支持，请转成 MOBI6 或 EPUB");
        return false;
    }
    if (h.compression == 17480u) {
        pdbClose(&pdb);
        docSetError("MOBI 为 HUFF 压缩，暂不支持，请用 Calibre 转 EPUB");
        return false;
    }
    if (h.compression != 1u && h.compression != 2u) {
        pdbClose(&pdb);
        docSetError("MOBI 压缩类型不支持");
        return false;
    }

    printf("[doc] mobi header: ver=%u comp=%u enc=%u recs=%u text_recs=%u "
           "first_image=%u cover=%d title='%s'\n",
           (unsigned)h.version, (unsigned)h.compression,
           (unsigned)h.encoding, (unsigned)pdb.num_records,
           (unsigned)h.text_records, (unsigned)h.first_image, (int)h.cover_offset,
           h.title);

    /* metadata fallbacks (the scan normally filled these already) */
    if (!b->meta.title[0] && h.title[0])
        snprintf(b->meta.title, sizeof(b->meta.title), "%s", h.title);
    if (!b->meta.author[0] && h.author[0])
        snprintf(b->meta.author, sizeof(b->meta.author), "%s", h.author);

    int cover = mobiPickCoverRecord(&pdb, &h);
    if (cover >= 0) {
        snprintf(b->cover_ref, sizeof(b->cover_ref), "%d", cover);
        b->cover_storage = DOC_IMAGE_STORAGE_MOBI;
    }

    bool ok = mobiTextParse(b, &pdb, &h);
    pdbClose(&pdb);
    return ok;
}

bool docMobiPeekMeta(const char *path, BookMeta *meta)
{
    if (!path || !path[0] || !meta)
        return false;
    MobiPdb pdb;
    if (!pdbOpen(&pdb, path))
        return false;
    MobiHeader h;
    bool ok = mobiHeaderParse(&pdb, &h);
    pdbClose(&pdb);
    if (!ok)
        return false;
    if (h.title[0])
        snprintf(meta->title, sizeof(meta->title), "%s", h.title);
    if (h.author[0])
        snprintf(meta->author, sizeof(meta->author), "%s", h.author);
    return true;
}

uint8_t *docMobiReadCoverFile(const char *path, size_t *out_size)
{
    if (out_size)
        *out_size = 0;
    if (!path || !path[0])
        return NULL;
    MobiPdb pdb;
    if (!pdbOpen(&pdb, path))
        return NULL;
    MobiHeader h;
    uint8_t *data = NULL;
    if (mobiHeaderParse(&pdb, &h)) {
        int rec = mobiPickCoverRecord(&pdb, &h);
        if (rec >= 0)
            data = pdbReadRecordAlloc(&pdb, (uint32_t)rec, out_size,
                                      DOC_MAX_IMAGE_BYTES);
    }
    pdbClose(&pdb);
    return data;
}

uint8_t *docMobiReadImage(const char *path, int record, size_t *out_size)
{
    if (out_size)
        *out_size = 0;
    if (!path || !path[0] || record < 0)
        return NULL;
    MobiPdb pdb;
    if (!pdbOpen(&pdb, path))
        return NULL;
    uint8_t *data = NULL;
    if ((uint32_t)record < pdb.num_records)
        data = pdbReadRecordAlloc(&pdb, (uint32_t)record, out_size,
                                  DOC_MAX_IMAGE_BYTES);
    pdbClose(&pdb);
    return data;
}
