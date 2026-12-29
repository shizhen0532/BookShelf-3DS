#pragma once
/*
 * doc.h - library scanning + document model for BookShelf 3DS.
 *
 * Text flow encoding (bookText): UTF-8 bytes, plus in-band markers
 *   0x01  at start of a line = heading style
 *   0x02  = inline image, consumes the next BookImageRef in order
 *   '\n'  = paragraph break
 *
 * Ownership: formats teammate (source/doc*.c, source/scan.c, source/zipwrap.c).
 * Contract frozen; extensions must be appended and announced.
 */
#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOOK_TEXT_CAP_BYTES   (24u * 1024u * 1024u)  /* TXT/EPUB decoded cap */
#define BOOK_PATH_MAX         512
#define BOOK_TITLE_MAX        192
#define BOOK_AUTHOR_MAX       128
#define BOOK_CHAPTER_MAX      128
#define BOOK_MAX_BOOKS        512
#define BOOK_MAX_IMAGES       4096
#define BOOK_MAX_CHAPTERS     512

typedef enum {
    BOOK_EPUB   = 0,   /* .epub */
    BOOK_TXT    = 1,   /* .txt  */
    BOOK_IMAGES = 2,   /* .cbz/.zip of images or a directory of images */
    BOOK_MOBI   = 3,   /* .mobi/.prc/.azw (v1.7.1, unencrypted MOBI6)   */
} BookKind;

typedef struct {
    char      title[BOOK_TITLE_MAX];    /* UTF-8 display title (metadata or filename) */
    char      author[BOOK_AUTHOR_MAX];  /* UTF-8, may be empty */
    char      path[BOOK_PATH_MAX];      /* sdmc:/... source path */
    BookKind  kind;
    uint64_t  file_size;
    /* v1.4 automatic series classification (filled by libBuildAutoCategories;
     * zero-initialised elsewhere, cat_id == 0xFFFF means "no category yet"). */
    int16_t   volume;      /* parsed volume/issue number, -1 = none            */
    uint8_t   vol_rank;    /* 0 = numbered volume, 1 = extra (番外/短篇/…)      */
    uint16_t  cat_id;      /* category index in CategoryList (auto mode only)  */
} BookMeta;

typedef struct {
    char      title[BOOK_CHAPTER_MAX];  /* UTF-8 chapter title, may be empty */
    uint32_t  text_offset;              /* byte offset into bookText() */
} BookChapter;

typedef struct {
    uint32_t  storage;                  /* 0 = zip entry (ref = entry path),
                                         * 1 = sdmc path,
                                         * 2 = MOBI PDB record (v1.7.1, ref =
                                         *     decimal PalmDB record number) */
    char      ref[BOOK_PATH_MAX];
} BookImageRef;

/* ---------------- library scan ---------------- */
typedef struct {
    BookMeta items[BOOK_MAX_BOOKS];
    int      count;
} Library;

typedef struct {
    int  files_seen;
    int  books_found;
    char current[BOOK_PATH_MAX];  /* file/dir being processed, for the progress UI */
} ScanProgress;

/* progress callback: return false to cancel the scan */
typedef bool (*ScanProgressFn)(const ScanProgress *p, void *user);

/* Recursively scans the SD roots listed in ARCHITECTURE.md. Fills lib (sorted
 * by title). Returns false when cancelled; lib->count may be 0. */
bool libScan(Library *lib, ScanProgressFn fn, void *user);

/* ---------------- library categories (v1.2, appended contract) ----------- */
/* Two-level browsing: the shelf first shows a category list, then the books of
 * the selected category. Categories are derived either from the SD folder
 * layout ("folder" mode) or from the book titles ("title" mode, series
 * grouping: "魔女之旅 01/02/03" -> "魔女之旅"). */
#define BOOK_MAX_CATEGORIES 160

typedef struct {
    char    name[BOOK_TITLE_MAX];  /* display name                            */
    char    key[BOOK_PATH_MAX];    /* folder path / series key / "" = all     */
    int     count;                 /* known book count, -1 = not counted yet  */
    uint8_t root_only;             /* folder mode: only direct files in key   */
    uint8_t is_all;                /* virtual "全部书籍" category              */
    uint8_t is_bookmark;           /* v1.5: virtual "书签" category           */
} BookCategory;

typedef struct {
    BookCategory items[BOOK_MAX_CATEGORIES];
    int          count;
} CategoryList;

/* Fast folder scan for the category list: every directory that directly
 * contains books becomes a category (recursively discovered, so
 * /books/Reader/魔女之旅 and /books/Reader are separate categories). No book
 * metadata is parsed (only directory entries), so startup stays fast even for
 * a large library. When the SD layout has no book sub-directories at all the
 * list is left empty and the caller should fall back to the flat v1.0 scan. */
bool libScanCategories(CategoryList *cats, ScanProgressFn fn, void *user);

/* Scan the books of one folder-mode category. Fast = file-name based (no EPUB
 * metadata parsing); titles/authors are refined lazily by libPeekBookMeta(). */
bool libScanCategory(Library *lib, const BookCategory *cat,
                     ScanProgressFn fn, void *user);
bool libScanCategoryFast(Library *lib, const BookCategory *cat,
                         ScanProgressFn fn, void *user);

/* Lazily refine one fast-scanned entry (EPUB metadata / TXT first line).
 * Returns true when title/author changed. */
bool libPeekBookMeta(BookMeta *meta);

/* Title mode: series key derivation + grouping of the whole library. */
void libTitleKey(const char *title, char *out, size_t cap);
void libBuildTitleCategories(const Library *all, CategoryList *cats);
/* Fill dst with the books of a title-mode category (based on
 * libBuildTitleCategories(); recomputes the grouping keys, no extra storage). */
void libTitleCategoryBooks(Library *dst, const Library *all,
                           const CategoryList *cats, const BookCategory *cat);

/* ---------------- automatic series classification (v1.4, appended) ------- */
/* Fast scan of every library root: only directory entries (file name / kind /
 * size) are read, so a big library lists in well under a second on the old
 * 3DS. EPUB metadata is peeked ONLY for bare-number file names such as
 * "1.epub"/"24.epub" (those carry no series name, so the real title is needed
 * to classify them). Titles are file-name based and may be refined later with
 * libPeekBookMeta(). No cache file is read or written. */
bool libScanFastAll(Library *lib, ScanProgressFn fn, void *user);

/* Group a fast-scanned library into virtual series folders ("自动分类"): derive
 * the series key + volume + rank of every book (file name first, with the
 * parent folder as fallback for bare-number names), assign every BookMeta its
 * cat_id, then build the categories:
 *   - one category per series with >= 2 books (sorted by name),
 *   - single-book spin-offs (e.g. "魔女之旅 番外") are merged into the base
 *     series when "<base> <suffix>" matches an existing series,
 *   - all remaining single books go into "其它单本",
 *   - "全部书籍" is appended last.
 * Also derives BookMeta.volume / vol_rank for ascending volume ordering. */
void libBuildAutoCategories(Library *lib, CategoryList *cats);

/* Fill dst with the books of one auto-mode category (cat_id or is_all based)
 * and sort them: numbered volumes ascending first, then extras, each by
 * natural title order. */
void libAutoCategoryBooks(Library *dst, const Library *all,
                          const CategoryList *cats, const BookCategory *cat);

/* Natural, numeric-aware ordering of UTF-8 titles: "第2卷" < "第10卷",
 * "01" < "02" < "10"; Chinese numeral runs (一二三…十百) are compared as
 * numbers too. */
int libNaturalCompare(const char *a, const char *b);

/* Reading progress for a batch of books from one progress.txt read (used by
 * the shelf progress badges): out_percent[i] = 0..100, -1 = not read yet. */
void bookProgressBatch(const BookMeta *books, int count, int *out_percent);

/* Atomic file replacement (v1.5 public): write-tmp + rename, with a fallback
 * that works on the real 3DS FAT (where libctru's rename does not overwrite an
 * existing destination file). Used by progress.txt / library.txt / bookmarks. */
bool docWriteFileAtomic(const char *path, const void *data, size_t len);

/* Scan cache ------------------------------------------------------------- */
/* /3ds/Reader/library.txt (UTF-8 text, one book per line, '\t' separated).
 * Returns false if the cache is missing/corrupt. */
bool libLoad(Library *lib);
bool libSave(const Library *lib);
void libSort(Library *lib);

/* ---------------- book open/close ---------------- */
typedef struct Book Book;

/* Loads the document content. Prints the reason to the app log on failure. */
Book *bookOpen(const BookMeta *meta);
void  bookClose(Book *b);

const BookMeta *bookMeta(const Book *b);
BookKind        bookKind(const Book *b);

/* Text flow (NULL for BOOK_IMAGES). len excludes the trailing NUL. */
const char *bookText(const Book *b, size_t *len);

int                bookChapterCount(const Book *b);
const BookChapter *bookChapters(const Book *b);

int                 bookImageCount(const Book *b);
const BookImageRef *bookImageRef(const Book *b, int index);

/* Returns a malloc'd copy of the raw image bytes (jpg/png), caller frees.
 * Works for zip entries (EPUB/CBZ) and sdmc files (image folders). */
uint8_t *bookReadImage(Book *b, int index, size_t *out_size);

/* Returns a malloc'd copy of the cover image bytes, or NULL if the document
 * has no cover. For BOOK_IMAGES: image 0. For EPUB: OPF cover, else first
 * image that precedes the first text. */
uint8_t *bookReadCover(Book *b, size_t *out_size);

/* Lightweight cover extraction straight from a file path, WITHOUT loading the
 * whole book (used by the shelf thumbnail generator: must be fast and cheap).
 * Returns malloc'd JPEG/PNG bytes or NULL. TXT -> NULL. */
uint8_t *bookReadCoverFile(const char *path, size_t *out_size);

/* error text of the last failed bookOpen (static, UTF-8, may be "") */
const char *bookLastError(void);

/* ---------------- progress persistence ---------------- */
/* /3ds/Reader/progress.txt: "<fnv1a64 path hex>\t<page>\t<percent>\n" */
typedef struct {
    int  page;      /* 0-based page index */
    int  percent;   /* 0..100 */
} BookProgress;

bool bookProgressLoad(const char *path, BookProgress *out);   /* false if none */
bool bookProgressSave(const char *path, const BookProgress *p);
void bookProgressForget(const char *path);

/* FNV-1a helpers (also used by thumb cache) */
uint64_t bookPathHash(const char *path);

#ifdef __cplusplus
}
#endif
