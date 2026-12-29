#pragma once
/*
 * app.h - BookShelf 3DS application state + internal UI contracts.
 * Ownership: Lead. Engine/formats do not include this header.
 */
#include <3ds.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "doc.h"
#include "bookmark.h"
#include "render.h"
#include "textdraw.h"
#include "theme.h"

#define APP_DATA_DIR   "sdmc:/3ds/Reader"
#define APP_THUMB_DIR  "sdmc:/3ds/Reader/thumbs"
#define APP_CFG_PATH   "sdmc:/3ds/Reader/config.txt"
#define APP_LOG_PATH   "sdmc:/3ds/Reader/debug.log"

#define APP_VERSION    "v1.8.0" /* shown in the shelf menu and written to debug.log */

#define SHELF_COLS 7
#define SHELF_ROWS 3
#define SHELF_PER_PAGE (SHELF_COLS * SHELF_ROWS)

typedef enum {
    APP_SCREEN_SHELF = 0,   /* category list / book shelf                 */
    APP_SCREEN_READER = 1,  /* dual-screen reader (+ optional MP3 player) */
    APP_SCREEN_WIFI = 2     /* v1.7 WiFi file transfer (QR + HTTP server) */
} AppScreen;

typedef struct {
    int  font_px;                 /* 12..20 */
    int  rotation;                /* 0/90/180/270 */
    char last_path[BOOK_PATH_MAX];
    int  last_percent;
    int  cat_mode;                /* 0 = folder categories, 1 = auto series    */
    char last_cat[BOOK_PATH_MAX]; /* last opened category key (restore)     */
    int  mp3_mode;                /* v1.7: 1 = MP3 + reading simultaneously   */
    int  version;                 /* config file version (migration)        */
} Prefs;

typedef struct ReaderView ReaderView;

typedef struct {
    Library      lib;             /* books of the current shelf view        */
    Library      full_lib;        /* title mode: every book (series grouping) */
    CategoryList cats;            /* category list for the shelf's first level */
    int          cat_mode;        /* 0 = folder, 1 = auto                    */
    int          cat_index;       /* selected category                       */
    bool         cat_view;        /* true = shelf shows categories, false = books */
    int          shelf_index;
    bool         lib_loaded;
    AppScreen    screen;
    Prefs        prefs;

    /* v1.5 bookmarks: the main menu gets a virtual "书签" category and the shelf
     * shows a bookmark list (grouped by book title) when it is entered. */
    BookmarkList bookmarks;
    bool         bookmark_view;   /* shelf shows the bookmark list           */
    int          bookmark_index;  /* selected bookmark row                   */
    int          bookmark_scroll; /* first visible row                       */

    Book        *book;
    ReaderView  *rv;
    int          book_index;

    /* exit / blocking-operation control */
    bool         quit;             /* leave the app (return to HOME)        */
    bool         abort_op;         /* cancel the current blocking operation */

    /* toast / busy */
    char        toast[160];
    uint64_t    toast_until;
    bool        busy;
    char        busy_msg[128];

    /* perf */
    uint32_t    fps;
    uint64_t    frames;
    uint64_t    fps_window_start;
    uint32_t    fps_window_frames;
} App;

extern App g_app;

/* ---------------- app core (app.c) ---------------- */
bool appInit(void);
void appExit(void);
void appUpdate(u32 down, u32 held, const touchPosition *touch);
void appDraw(void);
void appEnterShelf(void);
void appShowToast(const char *fmt, ...);
void appDrawBusy(const char *msg, int pct);
void appLog(const char *fmt, ...);
void appGoHome(void);          /* save + request app quit (return to HOME) */
void appRequestQuit(void);     /* quit flag consumed by main()             */
bool appServiceHome(void);     /* pump APT in blocking loops; false = quit */
bool appAbortRequested(void);  /* blocking layout/scan should abort        */
void appSaveProgress(bool force);
void appFrameStats(void);
uint64_t appNowMs(void);
bool appOpenBook(int index);
void appCloseBook(void);

/* ---------------- library / category flow (app.c) ---------------- */
const char *appCategoryModeName(void);   /* "自动分类" / "文件夹" */
void appEnterCategory(int index);        /* scan + show the books of a category */
void appBackToCategories(void);          /* return to the category list        */
void appRescan(void);                    /* X: rescan categories / category    */
void appToggleCategoryMode(void);        /* auto <-> folder classification     */
/* Last-read book (from config + progress.txt): title (file name if unknown),
 * percent (0..100, -1 = no progress). false when there is no reading history. */
bool appLastReadInfo(char *title, size_t cap, int *percent);
/* Shelf menu / boot shortcut: jump straight back into the last-read book. */
void appContinueLastReading(void);

/* ---------------- bookmarks (v1.5, app.c + UI) ---------------- */
/* Save one highlighted range of the book that is currently open (called by the
 * reader's SELECT bookmark mode). Returns false when the list/file failed. */
bool appSaveBookmark(int page, int percent, uint32_t start, uint32_t end,
                     const char *snippet);
/* Reload the bookmark list and show it in the shelf bookmark view. */
void appShowBookmarks(void);
/* Count available to the category list (bookmark category card). */
int appBookmarkCount(void);
/* Open the book of bookmark[index] and jump to the saved page/range. */
bool appOpenBookmark(int index);
/* Delete bookmark[index] (saves the file). */
bool appDeleteBookmark(int index);

/* ---------------- prefs (prefs.c) ---------------- */
void prefsLoad(Prefs *p);
void prefsSave(const Prefs *p);

/* ---------------- v1.7 MP3 sync mode / WiFi transfer (app.c) ---------------- */
/* Menu toggle: flip prefs.mp3_mode, persist it and relayout the open book
 * (single-top pagination while the player owns the bottom screen). */
void appToggleMp3Mode(void);
bool appMp3SyncOn(void);         /* prefs.mp3_mode != 0                     */
bool appMp3PlayerVisible(void);  /* reader + sync on + at least one MP3     */
/* Shelf menu -> WiFi transfer screen; appLeaveWifi returns to the shelf and
 * rescans the library when files were received. */
void appEnterWifi(void);
void appLeaveWifi(void);

/* ---------------- thumbnails (thumb.c) ---------------- */
typedef struct {
    RdTexture tex;
    int       src_w, src_h;
    bool      ok;
} Thumb;

/* Load the cached thumbnail for a book path (fast, no decode). */
bool thumbLoadCached(const char *book_path, Thumb *out);
/* Decode the cover of a book (slow: only call for the selected book). */
bool thumbDecode(const char *book_path, Thumb *out);
void thumbFree(Thumb *t);
/* procedural cover for books without a cover image (drawn by the shelf) */
void thumbDrawPlaceholder(float x, float y, float w, float h, const char *title,
                          const char *author, const char *kind);

/* ---------------- bookshelf UI (ui_shelf.c) ---------------- */
void uiShelfEnter(void);
void uiShelfUpdate(u32 down, u32 held, const touchPosition *touch);
void uiShelfDrawTop(void);
void uiShelfDrawBottom(void);

/* ---------------- reader UI (ui_reader.c) ---------------- */
void uiReaderEnter(void);
void uiReaderExit(void);
void uiReaderUpdate(u32 down, u32 held, const touchPosition *touch);
void uiReaderDrawTop(void);
void uiReaderDrawBottom(void);

/* Dual-screen reading layout: one page spans both screens (top = first chunk,
 * bottom = continuation). This footer/bar geometry is shared by the page
 * engine (reserves the space) and the reader UI (draws it). */
#define RV_HINTS_H     30   /* hint footer height at the bottom of the bottom screen */
#define RV_PROGRESS_H  10   /* slim progress bar strip at the bottom of the top screen */

/* swipe-to-turn threshold in logical (rotation-aware) bottom-screen pixels */
#define RV_SWIPE_MIN   30

typedef void (*RvProgressFn)(int percent);

/* ---------------- reader page engine (reader_view.c) ---------------- */
void rvSetProgress(RvProgressFn fn);
ReaderView *rvOpen(Book *book, int font_px, int rotation);
/* v1.7: open with the bottom screen reserved (single-top pagination) in one
 * pass; rvOpen() == rvOpenMode(..., false). */
ReaderView *rvOpenMode(Book *book, int font_px, int rotation, bool single_top);
void rvClose(ReaderView *rv);
bool rvRelayout(ReaderView *rv, int font_px, int rotation);
int  rvPageCount(const ReaderView *rv);
int  rvPage(const ReaderView *rv);
void rvSetPage(ReaderView *rv, int page);
int  rvPercent(const ReaderView *rv);
bool rvPageIsImage(const ReaderView *rv);
bool rvImageReady(const ReaderView *rv);
/* image-page helpers used to keep the illustration across a rotation:
 * returns the image index of the current page (-1 for text pages) and the
 * first page index that shows the given image (-1 when unknown). */
int  rvPageImageIndex(const ReaderView *rv);
int  rvPageForImage(ReaderView *rv, int image_index);
/* decode the current image page if needed (blocking; call outside the frame) */
void rvPreload(ReaderView *rv);
/* draw the current page on the top screen (header + text/image + progress bar) */
void rvDrawTop(ReaderView *rv);
/* draw the continuation of the current page on the bottom screen (no hints) */
void rvDrawBottom(ReaderView *rv);
const char *rvChapterTitle(const ReaderView *rv);
int  rvChapterIndex(const ReaderView *rv);
int  rvChapterCount(const ReaderView *rv);
/* chapter navigation: returns true when the page changed */
bool rvJumpChapter(ReaderView *rv, int delta);
bool rvJumpPercent(ReaderView *rv, int percent);
bool rvJumpToChapter(ReaderView *rv, int chapter);
/* used by progress restore */
int  rvPageForPercent(ReaderView *rv, int percent);
/* ---------------- bookmark selection support (v1.5) ---------------------- */
/* Line geometry of the current page. Lines are ordered top screen first, then
 * bottom screen (reading order). A line's byte range is [start,end) in the book
 * text flow; x/y/w are the logical screen coordinates of the line box. */
int  rvPageLineCount(const ReaderView *rv);
bool rvPageLineInfo(const ReaderView *rv, int line, uint32_t *start,
                    uint32_t *end, int *screen, float *x, float *y, float *w);
/* Line index containing a byte offset on the current page (-1 if not here). */
int  rvPageLineForOffset(const ReaderView *rv, uint32_t offset);
/* Highlight a byte range while drawing (0xFFFFFFFF for start clears it). */
void rvSetHighlight(ReaderView *rv, uint32_t start, uint32_t end);
/* keep the reading position across layout changes (rotation / font size):
 * returns the byte offset of the current page in the text flow (0xFFFFFFFF
 * when the page has no text, e.g. an image-only page) and maps a byte offset
 * back to the page that contains it. */
uint32_t rvCurrentOffset(const ReaderView *rv);
int  rvPageForOffset(ReaderView *rv, uint32_t offset);
/* v1.7: reserve the bottom screen (MP3 player) -> paginate the top screen
 * only, so a page turn never skips text hidden behind the player.  The caller
 * preserves the reading position via rvCurrentOffset()/rvPageForOffset(). */
void rvSetSingleTop(ReaderView *rv, bool on);
bool rvSingleTop(const ReaderView *rv);

/* ---------------- layout helpers ---------------- */
void uiEnsureDirs(void);
void uiTopBar(const char *title, const char *right, bool dark);
void uiHintsBottom(const char *hints);
const char *bookKindName(BookKind k);
void formatBytes(uint64_t bytes, char *out, size_t cap);

/* touch helpers (logical bottom coords) */
static inline bool uiHit(float x, float y, float w, float h, float px, float py)
{
    return px >= x && px <= x + w && py >= y && py <= y + h;
}
