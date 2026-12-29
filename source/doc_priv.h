#pragma once
/*
 * doc_priv.h - INTERNAL definitions shared by the document modules
 * (doc.c / doc_txt.c / doc_epub.c / doc_img.c / scan.c).
 *
 * Not part of the frozen public contract; keep out of include/. The public
 * types live in include/doc.h, the zip API in include/zipwrap.h.
 */
#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "doc.h"
#include "zipwrap.h"

#define DOC_MAX_IMAGE_BYTES  (64u * 1024u * 1024u)
#define DOC_IMAGE_STORAGE_ZIP 0u
#define DOC_IMAGE_STORAGE_SD  1u

/* The document held in RAM while a book is open (heap owned by doc.c). */
struct Book {
    BookMeta      meta;
    char         *text;          /* UTF-8 + markers, NUL terminated; NULL if images */
    size_t        text_len;
    BookChapter  *chapters;      /* malloc'd, chapter_count valid entries         */
    int           chapter_count;
    BookImageRef *images;        /* malloc'd, image_count valid entries           */
    int           image_count;
    ZipZip       *zip;           /* open zip for EPUB / CBZ, NULL otherwise       */
    char          cover_ref[BOOK_PATH_MAX];
    uint32_t      cover_storage; /* DOC_IMAGE_STORAGE_* (only if cover_ref[0])    */
    int           cover_image_index; /* fallback: first flow image before text, -1 */
};

/* ---- error text (bookLastError) ---------------------------------------- */
void docSetError(const char *msg);
void docSetErrorf(const char *fmt, ...);

/* ---- small file & path helpers (doc.c) --------------------------------- */
uint8_t *docReadWholeFile(const char *path, size_t *out_size, size_t cap);
/* Reads at most max_bytes from the start of a file (metadata probes). */
uint8_t *docReadFileHead(const char *path, size_t max_bytes, size_t *out_len);
bool docWriteFileAtomic(const char *path, const void *data, size_t len);
bool docMakeDirs(const char *path);            /* mkdir -p                   */
bool docEnsureParentDir(const char *path);     /* mkdir -p of dirname(path)  */
const char *docPathBase(const char *path);     /* after last '/' or '\\'     */
void docPathDir(const char *path, char *out, size_t cap); /* "" when none    */
/* Joins dir + relative href, resolves "./" and "../", percent-decodes the
 * href, and returns false for absolute URLs ("http:", "https:", "data:") or
 * when the result does not fit. Empty dir = zip root. */
bool docPathJoin(char *out, size_t cap, const char *dir, const char *rel);
void docUrlDecode(char *s);                    /* in place %XX               */
bool docHasExt(const char *path, const char *ext);   /* ext without dot      */
bool docIsImageName(const char *name);         /* .jpg/.jpeg/.png          */

/* ---- UTF-8 helpers (doc.c) --------------------------------------------- */
int      docUtf8Decode(const char *s, uint32_t *cp);   /* bytes, >=1, U+FFFD */
int      docUtf8Encode(uint32_t cp, char out[4]);
int      docUtf8Count(const char *s);
bool     docUtf8Valid(const uint8_t *data, size_t len);
bool     docIsCjk(uint32_t cp);   /* CJK/kana/fullwidth: no space needed */

/* ---- encodings (doc_txt.c) --------------------------------------------- */
enum {
    DOC_ENC_UTF8 = 0,
    DOC_ENC_UTF16LE,
    DOC_ENC_UTF16BE,
    DOC_ENC_GBK,        /* GBK / GB2312 / GB18030 2-byte; 4-byte -> '?' */
};

/* BOM first; otherwise UTF-8 validation over the sample; else GBK. */
int docDetectEncoding(const uint8_t *data, size_t len);
/* Transcodes a whole buffer to UTF-8 (malloc'd, NUL terminated). Strips a
 * leading BOM, replaces undecodable bytes with U+FFFD / '?'. Returns NULL when
 * the output would exceed cap or on OOM; *out_len = produced bytes. */
char *docBytesToUtf8(const uint8_t *data, size_t len, int enc, size_t cap,
                     size_t *out_len);
bool     docGbkEnsureTable(void);              /* loads romfs:/gbk.bin lazily */
uint32_t docGbkLookup(uint8_t lead, uint8_t trail);

/* ---- growable byte buffer (doc.c) -------------------------------------- */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
    size_t hard_cap;   /* absolute ceiling (BOOK_TEXT_CAP_BYTES etc.) */
    bool   overflow;
} DocBuf;

bool docBufInit(DocBuf *b, size_t initial, size_t hard_cap);
bool docBufReserve(DocBuf *b, size_t extra);
bool docBufAppend(DocBuf *b, const void *p, size_t n);
bool docBufAppendChar(DocBuf *b, char c);
bool docBufAppendUtf8(DocBuf *b, uint32_t cp);
void docBufFree(DocBuf *b);

/* ---- Book array helpers (doc.c) ---------------------------------------- */
bool docAddImage(Book *b, uint32_t storage, const char *ref);
bool docAddChapter(Book *b, const char *title, uint32_t text_offset);

/* ---- module entry points ----------------------------------------------- */
bool docTxtOpen(Book *b);
bool docEpubOpen(Book *b);
bool docImagesOpen(Book *b);

/* Cheap metadata-only probes for scan.c (no text / spine processing). */
bool docEpubPeekMeta(const char *path, BookMeta *meta);   /* title/author only */

/* bookReadCoverFile() backends (no full-book load, no image decode). */
uint8_t *docEpubReadCoverFile(const char *path, size_t *out_size);
uint8_t *docImagesReadCoverFile(const char *path, size_t *out_size);

/* Number of image files directly inside dir (capped), for scan detection. */
int docCountImagesInDir(const char *dir);
