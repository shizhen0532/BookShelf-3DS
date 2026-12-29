#pragma once
/*
 * bookmark.h - v1.5 bookmarks: highlighted text ranges saved per book.
 *
 * Storage: sdmc:/3ds/Reader/bookmarks.txt (UTF-8 text, one bookmark per line,
 * tab separated, backslash-escaped). The file is written through
 * docWriteFileAtomic(), which works around libctru/FatFS's non-POSIX rename.
 *
 * Ownership: formats/storage teammate (source/bookmark.c). UI uses the list via
 * app.c (load/save on demand); the list is small (<= BOOKMARK_MAX entries).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "doc.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BOOKMARK_MAX          256
#define BOOKMARK_SNIPPET_MAX  96
#define BOOKMARK_PATH         "sdmc:/3ds/Reader/bookmarks.txt"

typedef struct {
    char     path[BOOK_PATH_MAX];        /* book path (sdmc:/...)              */
    char     book_title[BOOK_TITLE_MAX]; /* display title at save time         */
    int      page;                       /* 0-based page index at save time    */
    int      percent;                    /* 0..100                             */
    uint32_t start;                      /* start byte offset into book text   */
    uint32_t end;                        /* end byte offset (exclusive)        */
    char     snippet[BOOKMARK_SNIPPET_MAX]; /* UTF-8 text of the selection     */
    uint64_t created_ms;                 /* app clock at save time (ordering)  */
} Bookmark;

typedef struct {
    Bookmark items[BOOKMARK_MAX];
    int      count;
} BookmarkList;

/* Load the bookmark file. Always returns a valid (possibly empty) list; the
 * return value is false only on allocation/read errors (not "file missing"). */
bool bookmarksLoad(BookmarkList *bm);

/* Persist the list (atomic write). Returns false when the file could not be
 * written (caller logs it). */
bool bookmarksSave(const BookmarkList *bm);

/* Append one bookmark. Duplicates (same path + start + end + page) replace the
 * old entry. Returns the stored index, or -1 when the list is full. */
int bookmarksAdd(BookmarkList *bm, const Bookmark *b);

/* Remove one entry (shifts the rest). Returns false on bad index. */
bool bookmarksRemoveAt(BookmarkList *bm, int index);

/* Number of bookmarks for one book path. */
int bookmarksCountForPath(const BookmarkList *bm, const char *path);

#ifdef __cplusplus
}
#endif
