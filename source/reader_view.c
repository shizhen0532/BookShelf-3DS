/*
 * reader_view.c - text pagination + page drawing engine for BookShelf 3DS.
 *
 * The book text flow (see doc.h) is UTF-8 with in-band markers:
 *   0x01 heading marker at line start, 0x02 inline image marker, '\n' break.
 *
 * Dual-screen reading (v1.1): one "page" spans BOTH screens. The top screen
 * shows the first chunk of the page and the bottom screen continues the same
 * text flow. A page turn advances both screens at once, so the reader sees
 * about twice as much text per turn and never loses a sentence between the
 * screens. The top screen keeps a compact header + a slim progress bar at its
 * bottom edge; the bottom screen footer hint bar is drawn by ui_reader.c.
 *
 * Pagination walks the flow once per layout (font size + rotation), measuring
 * the top chunk with the top wrap width and the bottom chunk with the bottom
 * wrap width, and stores a page table of byte ranges (and image pages).
 * Drawing a page re-walks just that page's bytes with the same nextLine()
 * routine and the same wrap widths, so pagination and renderer always agree.
 */
#include "app.h"
#include "img_decode.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RV_MARGIN        10
#define RV_HEADER_H      18
#define RV_MAX_PAGES     200000
#define RV_MAX_LINE_BUF  1024

typedef struct {
    uint32_t top_start;   /* byte range drawn on the top screen (empty: 0/0) */
    uint32_t top_end;
    uint32_t bot_start;   /* byte range drawn on the bottom screen          */
    uint32_t bot_end;
    int32_t  image;       /* image index when the TOP screen is an image    */
    uint16_t chapter;     /* chapter index at this page                     */
    uint8_t  is_image;    /* top screen shows an illustration page          */
    uint8_t  lines_top;
    uint8_t  lines_bot;
} Page;

struct ReaderView {
    Book *book;
    int   font_px;
    int   rotation;

    Page *pages;
    int   page_count;
    int   pages_cap;
    int   page;

    /* logical screen sizes for the current rotation (top / bottom) */
    int   top_w, top_h;
    int   bot_w, bot_h;
    /* text areas: top chunk below the header, bottom chunk above the hints */
    int   top_x, top_y, top_wrap_w;
    int   bot_x, bot_y, bot_wrap_w;
    int   line_h;
    int   top_lines, bot_lines;

    int   chapter_count;

    RdTexture img;
    int       img_page;     /* page index owning the texture, -1 = none */
    bool      img_failed;

    /* v1.5 bookmark selection: byte range to highlight behind the text while
     * drawing both screens. 0xFFFFFFFF = no highlight. */
    uint32_t hl_start;
    uint32_t hl_end;

    /* v1.7: when the bottom screen is reserved for the MP3 player the page
     * table is built from the top screen only (no text hidden behind the
     * player, page turns advance exactly what is visible). */
    int single_top;
};

static void (*s_progress)(int percent);

void rvSetProgress(RvProgressFn fn) { s_progress = fn; }

/* ---------------- layout helpers ---------------- */
static int advOf(const ReaderView *rv, uint32_t cp)
{
    if (cp >= 0x2E80 && cp <= 0x9FFF) return rv->font_px;   /* CJK ideographs */
    if (cp >= 0x3000 && cp <= 0x30FF) return rv->font_px;   /* CJK punct/kana */
    if (cp >= 0xFF00 && cp <= 0xFFEF) return rv->font_px;   /* fullwidth      */
    if (cp >= 0xAC00 && cp <= 0xD7AF) return rv->font_px;   /* hangul         */
    return (int)lroundf(textCharWidth(cp));
}

static bool isClosingPunct(uint32_t cp)
{
    switch (cp) {
    case 0x3002: case 0xFF0C: case 0x3001: case 0xFF1B: case 0xFF1A:
    case 0xFF1F: case 0xFF01: case 0xFF09: case 0x3011: case 0x300B:
    case 0x300D: case 0x300F: case 0x2019: case 0x201D: case 0x2026:
    case 0x2014: case 0x00B7: case '.': case ',': case ';': case ':':
    case '?': case '!': case ')': case ']': case '}': case '%': case '"':
        return true;
    default:
        return false;
    }
}

static bool isOpeningPunct(uint32_t cp)
{
    switch (cp) {
    case 0x300C: case 0x300E: case 0x3010: case 0xFF08: case 0x300A:
    case 0x2018: case 0x201C: case '(': case '[': case '{': case '"':
        return true;
    default:
        return false;
    }
}

/* Returns the byte offset where the line that starts at `pos` ends (exclusive).
 * In-band control markers are consumed/skipped. Never returns <= pos.
 * `wrap_w` is the line width of the screen area being measured. */
static uint32_t nextLine(const ReaderView *rv, const char *t, uint32_t len,
                         uint32_t pos, int wrap_w, int *out_heading)
{
    int heading = 0;
    if (pos < len && (unsigned char)t[pos] == 0x01) {
        heading = 1;
        pos++;
    }
    if (out_heading) *out_heading = heading;
    if (pos >= len) return pos;

    const uint32_t start = pos;
    uint32_t p = pos;
    int w = 0;
    uint32_t prev_cp = 0;
    int prev_adv = 0;

    while (p < len) {
        const unsigned char c = (unsigned char)t[p];
        if (c == '\n') { p++; break; }
        if (c == 0x02 || c == 0x01) break;
        int n = 0;
        uint32_t cp = textDecodeUtf8(t + p, &n);
        if (n <= 0) n = 1;
        int adv = advOf(rv, cp);
        if (w + adv > wrap_w && w > 0) {
            if (isClosingPunct(cp) && w + adv <= wrap_w + rv->font_px) {
                /* allow one hanging closing punctuation */
            } else if (prev_cp && isOpeningPunct(prev_cp) && p > start) {
                /* move the opening punctuation to the next line */
                p -= (uint32_t)prev_adv;
                break;
            } else {
                break;
            }
        }
        w += adv;
        prev_cp = cp;
        prev_adv = n;
        p += (uint32_t)n;
    }
    if (p <= start) {
        int n = textUtf8Len((unsigned char)t[start]);
        p = start + (uint32_t)(n > 0 ? n : 1);
    }
    if (p > len) p = len;
    return p;
}

/* ---------------- page table ---------------- */
static bool pagePush(ReaderView *rv, const Page *pg)
{
    if (rv->page_count >= RV_MAX_PAGES) return false;
    if (rv->page_count >= rv->pages_cap) {
        int cap = rv->pages_cap ? rv->pages_cap * 2 : 256;
        Page *np = (Page *)realloc(rv->pages, (size_t)cap * sizeof(Page));
        if (!np) return false;
        rv->pages = np;
        rv->pages_cap = cap;
    }
    rv->pages[rv->page_count++] = *pg;
    return true;
}

/* Fill one screen chunk of lines into [*pos, len). Stops at max_lines, EOF or
 * the next image marker. Returns the number of lines consumed. */
static int fillChunk(const ReaderView *rv, const char *t, uint32_t len,
                     uint32_t *pos, int max_lines, int wrap_w)
{
    int lines = 0;
    while (lines < max_lines && *pos < len) {
        if ((unsigned char)t[*pos] == 0x02) break;   /* image marker: new page */
        uint32_t end = nextLine(rv, t, len, *pos, wrap_w, NULL);
        if (end <= *pos) { (*pos)++; continue; }
        *pos = end;
        lines++;
    }
    return lines;
}

static bool buildPages(ReaderView *rv)
{
    free(rv->pages);
    rv->pages = NULL;
    rv->page_count = 0;
    rv->pages_cap = 0;
    rv->page = 0;

    const BookKind kind = bookKind(rv->book);
    if (kind == BOOK_IMAGES) {
        /* image books: one illustration per page on the top screen; the bottom
         * screen shows the page counter (no text flow to continue). */
        const int n = bookImageCount(rv->book);
        for (int i = 0; i < n; i++) {
            Page pg;
            memset(&pg, 0, sizeof(pg));
            pg.image = i;
            pg.is_image = 1;
            pg.chapter = 0;
            pagePush(rv, &pg);
        }
        if (rv->page_count == 0) {
            Page pg;
            memset(&pg, 0, sizeof(pg));
            pg.image = -1;
            pagePush(rv, &pg);
        }
        rv->chapter_count = 0;
        return rv->page_count > 0;
    }

    size_t len = 0;
    const char *t = bookText(rv->book, &len);
    if (!t || len == 0) {
        Page pg;
        memset(&pg, 0, sizeof(pg));
        pg.image = -1;
        pagePush(rv, &pg);
        return rv->page_count > 0;
    }
    if (len > 0x7FFFFFF0u) len = 0x7FFFFFF0u;

    const int nch = bookChapterCount(rv->book);
    const BookChapter *chs = bookChapters(rv->book);
    int chapter = 0;
    int img = 0;
    int last_pct = -1;

    uint32_t pos = 0;
    while (pos < len) {
        if (appAbortRequested()) return false;
        textSetSize(rv->font_px);   /* progress frames may have changed this */
        Page pg;
        memset(&pg, 0, sizeof(pg));
        pg.image = -1;
        while (chapter + 1 < nch && chs[chapter + 1].text_offset <= pos)
            chapter++;
        pg.chapter = (uint16_t)(chapter < 0 ? 0 : chapter);

        if ((unsigned char)t[pos] == 0x02) {
            /* illustration starts the page; the bottom screen continues with
             * the text that follows it (if any) */
            pg.is_image = 1;
            pg.image = img++;
            pos++;
            pg.top_start = pg.top_end = pos;
        } else {
            pg.top_start = pos;
            pg.lines_top = (uint8_t)fillChunk(rv, t, (uint32_t)len, &pos,
                                              rv->top_lines, rv->top_wrap_w);
            pg.top_end = pos;
        }

        pg.bot_start = pg.bot_end = pos;
        if (!rv->single_top && pos < len && (unsigned char)t[pos] != 0x02) {
            pg.lines_bot = (uint8_t)fillChunk(rv, t, (uint32_t)len, &pos,
                                              rv->bot_lines, rv->bot_wrap_w);
            pg.bot_end = pos;
        }

        /* safety net: never store an empty page (would stall the reader) */
        if (pg.top_start == pg.top_end && pg.bot_start == pg.bot_end && !pg.is_image) {
            pos++;
            continue;
        }
        pagePush(rv, &pg);

        if (s_progress) {
            const int pct = (int)((uint64_t)pos * 100u / len);
            if (pct != last_pct) {
                last_pct = pct;
                s_progress(pct);
            }
        }
    }
    if (rv->page_count == 0) {
        Page pg;
        memset(&pg, 0, sizeof(pg));
        pg.image = -1;
        pagePush(rv, &pg);
    }
    rv->chapter_count = nch;
    if (s_progress) s_progress(100);
    return true;
}

static void freePageTexture(ReaderView *rv)
{
    if (rv->img.ok) rdTextureFree(&rv->img);
    rv->img_page = -1;
    rv->img_failed = false;
}

/* Work out the text areas for the requested rotation:
 *   landscape (0/180): top 400x240 -> header + text + slim progress bar
 *                      bottom 320x240 -> text + hint footer (drawn by UI)
 *   portrait (90/270): top 240x400, bottom 240x320 (same structure)      */
static void layoutAreas(ReaderView *rv)
{
    const int portrait = (rv->rotation % 180) != 0;
    rv->top_w = portrait ? 240 : 400;
    rv->top_h = portrait ? 400 : 240;
    rv->bot_w = portrait ? 240 : 320;
    rv->bot_h = portrait ? 320 : 240;

    rv->top_x = RV_MARGIN;
    rv->top_y = RV_HEADER_H + 2;
    rv->top_wrap_w = rv->top_w - RV_MARGIN * 2;
    const int top_content_h = rv->top_h - rv->top_y - RV_PROGRESS_H - 2;

    rv->bot_x = RV_MARGIN;
    rv->bot_y = 8;
    rv->bot_wrap_w = rv->bot_w - RV_MARGIN * 2;
    const int bot_content_h = rv->bot_h - RV_HINTS_H - rv->bot_y - 2;

    textSetSize(rv->font_px);
    rv->line_h = (int)ceilf(textLineHeight());
    if (rv->line_h < rv->font_px) rv->line_h = rv->font_px + 2;
    rv->top_lines = top_content_h / rv->line_h;
    if (rv->single_top)
        rv->bot_lines = 0;   /* bottom screen is the MP3 player */
    else
        rv->bot_lines = bot_content_h / rv->line_h;
    if (rv->top_lines < 1) rv->top_lines = 1;
    if (rv->bot_lines < 0) rv->bot_lines = 0;
}

bool rvRelayout(ReaderView *rv, int font_px, int rotation)
{
    if (!rv) return false;
    if (font_px < TEXT_MIN_SIZE) font_px = TEXT_MIN_SIZE;
    if (font_px > 20) font_px = 20;
    int rot = rotation % 360;
    if (rot < 0) rot += 360;
    rot = (rot / 90 % 4) * 90;

    rv->font_px = font_px;
    rv->rotation = rot;
    layoutAreas(rv);
    rv->hl_start = 0xFFFFFFFFu;   /* a new layout invalidates the old range */
    rv->hl_end = 0;
    freePageTexture(rv);
    return buildPages(rv);
}
ReaderView *rvOpenMode(Book *book, int font_px, int rotation, bool single_top)
{
    if (!book) return NULL;
    ReaderView *rv = (ReaderView *)calloc(1, sizeof(ReaderView));
    if (!rv) return NULL;
    rv->book = book;
    rv->img_page = -1;
    rv->single_top = single_top ? 1 : 0;
    if (!rvRelayout(rv, font_px, rotation)) {
        free(rv);
        return NULL;
    }
    if (bookKind(book) != BOOK_IMAGES) {
        size_t len = 0;
        bookText(book, &len);
        appLog("rv: open text len=%u pages=%d single_top=%d", (unsigned)len,
               rv->page_count, rv->single_top);
    }
    return rv;
}

ReaderView *rvOpen(Book *book, int font_px, int rotation)
{
    return rvOpenMode(book, font_px, rotation, false);
}

void rvClose(ReaderView *rv)
{
    if (!rv) return;
    freePageTexture(rv);
    free(rv->pages);
    free(rv);
}

int rvPageCount(const ReaderView *rv) { return rv ? rv->page_count : 0; }
int rvPage(const ReaderView *rv) { return rv ? rv->page : 0; }
int rvChapterCount(const ReaderView *rv) { return rv ? rv->chapter_count : 0; }
bool rvPageIsImage(const ReaderView *rv)
{
    if (!rv || rv->page < 0 || rv->page >= rv->page_count) return false;
    return rv->pages[rv->page].is_image != 0;
}
bool rvImageReady(const ReaderView *rv)
{
    return rv && rv->img.ok && rv->img_page == rv->page;
}

int rvPageImageIndex(const ReaderView *rv)
{
    if (!rv || rv->page < 0 || rv->page >= rv->page_count) return -1;
    const Page *pg = &rv->pages[rv->page];
    return pg->is_image ? (int)pg->image : -1;
}

int rvPageForImage(ReaderView *rv, int image_index)
{
    if (!rv || image_index < 0) return -1;
    for (int i = 0; i < rv->page_count; i++)
        if (rv->pages[i].is_image && (int)rv->pages[i].image == image_index) return i;
    return -1;
}

void rvSetPage(ReaderView *rv, int page)
{
    if (!rv) return;
    if (page < 0) page = 0;
    if (page >= rv->page_count) page = rv->page_count - 1;
    if (page == rv->page) return;
    if (rv->pages[rv->page].is_image) freePageTexture(rv);
    rv->page = page;
    /* the highlight belongs to the page it was made on */
    rv->hl_start = 0xFFFFFFFFu;
    rv->hl_end = 0;
}

int rvPercent(const ReaderView *rv)
{
    if (!rv || rv->page_count <= 1) return 0;
    return (int)((int64_t)rv->page * 100 / (rv->page_count - 1));
}

int rvPageForPercent(ReaderView *rv, int percent)
{
    if (!rv || rv->page_count <= 0) return 0;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    return (int)((int64_t)percent * (rv->page_count - 1) / 100);
}

/* Byte offset where the text flow of a page starts (image-only pages use the
 * position right after the image marker). Used to keep the reading position
 * when the layout changes (rotation / font size). */
static uint32_t pageFlowStart(const Page *pg)
{
    return pg->top_start < pg->bot_start ? pg->top_start : pg->bot_start;
}

static uint32_t pageFlowEnd(const Page *pg)
{
    return pg->top_end > pg->bot_end ? pg->top_end : pg->bot_end;
}

uint32_t rvCurrentOffset(const ReaderView *rv)
{
    if (!rv || rv->page < 0 || rv->page >= rv->page_count) return 0xFFFFFFFFu;
    return pageFlowStart(&rv->pages[rv->page]);
}

int rvPageForOffset(ReaderView *rv, uint32_t offset)
{
    if (!rv || rv->page_count <= 0 || offset == 0xFFFFFFFFu) return 0;
    /* pages are sorted by flow start: find the last page starting at or before
     * the requested offset, then clamp into that page's range */
    int lo = 0, hi = rv->page_count - 1, best = 0;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (pageFlowStart(&rv->pages[mid]) <= offset) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    if (offset > pageFlowEnd(&rv->pages[best]) && best + 1 < rv->page_count)
        best++;
    return best;
}

/* v1.7: reserve the bottom screen for the MP3 player. Rebuilds the page table
 * and keeps the reading position by byte offset (the page count changes). */
void rvSetSingleTop(ReaderView *rv, bool on)
{
    if (!rv) return;
    const int want = on ? 1 : 0;
    if (rv->single_top == want) return;
    const uint32_t off = rvCurrentOffset(rv);
    rv->single_top = want;
    layoutAreas(rv);
    rv->hl_start = 0xFFFFFFFFu;
    rv->hl_end = 0;
    freePageTexture(rv);
    if (!buildPages(rv)) {
        rv->single_top = !want;
        layoutAreas(rv);
        buildPages(rv);
        appLog("rv: single_top=%d relayout FAILED (reverted)", want);
        return;
    }
    rvSetPage(rv, rvPageForOffset(rv, off));
    appLog("rv: single_top=%d pages=%d page=%d off=%u", want, rv->page_count,
           rv->page, (unsigned)off);
}

bool rvSingleTop(const ReaderView *rv)
{
    return rv && rv->single_top;
}

/* ---------------- v1.5 bookmark selection geometry ---------------- */
/* One text line of the current page, in the same geometry the renderer uses. */
typedef struct {
    uint32_t start;    /* byte range [start,end) in the book text flow       */
    uint32_t end;
    int      screen;   /* 0 = top screen, 1 = bottom screen                  */
    float    x, y, w;  /* logical coordinates of the line box (w = wrap w)   */
} RvLine;

/* Walk one screen chunk exactly like drawTextChunk(): same nextLine() call and
 * same wrap width, so selection geometry always matches what is drawn. Fills
 * *out when `want` == base + local line index. Returns the chunk's line count. */
static int chunkLines(const ReaderView *rv, const char *t, uint32_t len,
                      uint32_t cstart, uint32_t cend, int max_lines,
                      int wrap_w, int screen, float x, float y, int base,
                      int want, RvLine *out)
{
    if (cstart >= cend || max_lines <= 0) return 0;
    if (cend > len) cend = len;
    if (cstart >= cend) return 0;
    uint32_t pos = cstart;
    int n = 0;
    while (pos < cend && n < max_lines) {
        const uint32_t stop = nextLine(rv, t, cend, pos, wrap_w, NULL);
        if (stop <= pos) break;
        if (out && want == base + n) {
            out->start = pos;
            out->end = stop;
            out->screen = screen;
            out->x = x;
            out->y = y + (float)(n * rv->line_h);
            out->w = (float)wrap_w;
        }
        pos = stop;
        n++;
    }
    return n;
}

/* Enumerate the current page in reading order: top-screen chunk first, then the
 * bottom-screen continuation. Fills *out for line index `want` (-1 = count). */
static int enumerateLines(const ReaderView *rv, int want, RvLine *out)
{
    if (!rv || rv->page < 0 || rv->page >= rv->page_count) return 0;
    const Page *pg = &rv->pages[rv->page];
    size_t len = 0;
    const char *t = bookText(rv->book, &len);
    if (!t) return 0;
    const uint32_t tlen = (len > 0x7FFFFFF0u) ? 0x7FFFFFF0u : (uint32_t)len;
    const int ntop = chunkLines(rv, t, tlen, pg->top_start, pg->top_end,
                                rv->top_lines, rv->top_wrap_w, 0,
                                (float)rv->top_x, (float)rv->top_y, 0,
                                want, out);
    const int nbot = chunkLines(rv, t, tlen, pg->bot_start, pg->bot_end,
                                rv->bot_lines, rv->bot_wrap_w, 1,
                                (float)rv->bot_x, (float)rv->bot_y, ntop,
                                want, out);
    return ntop + nbot;
}

int rvPageLineCount(const ReaderView *rv)
{
    return enumerateLines(rv, -1, NULL);
}

bool rvPageLineInfo(const ReaderView *rv, int line, uint32_t *start,
                    uint32_t *end, int *screen, float *x, float *y, float *w)
{
    if (!rv || line < 0) return false;
    RvLine ln;
    const int n = enumerateLines(rv, line, &ln);
    if (line >= n) return false;
    if (start) *start = ln.start;
    if (end) *end = ln.end;
    if (screen) *screen = ln.screen;
    if (x) *x = ln.x;
    if (y) *y = ln.y;
    if (w) *w = ln.w;
    return true;
}

int rvPageLineForOffset(const ReaderView *rv, uint32_t offset)
{
    if (!rv || offset == 0xFFFFFFFFu) return -1;
    const int n = enumerateLines(rv, -1, NULL);
    for (int i = 0; i < n; i++) {
        RvLine ln;
        if (!enumerateLines(rv, i, &ln)) break;
        if (offset >= ln.start && offset < ln.end) return i;
    }
    return -1;
}

void rvSetHighlight(ReaderView *rv, uint32_t start, uint32_t end)
{
    if (!rv) return;
    if (start == 0xFFFFFFFFu || end <= start) {
        rv->hl_start = 0xFFFFFFFFu;
        rv->hl_end = 0;
        return;
    }
    rv->hl_start = start;
    rv->hl_end = end;
}

int rvChapterIndex(const ReaderView *rv)
{
    if (!rv || rv->page < 0 || rv->page >= rv->page_count) return 0;
    return rv->pages[rv->page].chapter;
}

const char *rvChapterTitle(const ReaderView *rv)
{
    if (!rv) return "";
    const int n = bookChapterCount(rv->book);
    const BookChapter *chs = bookChapters(rv->book);
    const int ci = rvChapterIndex(rv);
    if (!chs || n <= 0 || ci < 0 || ci >= n) return "";
    return chs[ci].title;
}

bool rvJumpChapter(ReaderView *rv, int delta)
{
    if (!rv || rv->page_count <= 0) return false;
    const int target = rvChapterIndex(rv) + delta;
    if (target < 0 || target >= rv->chapter_count) return false;
    for (int i = 0; i < rv->page_count; i++) {
        if (rv->pages[i].chapter >= target) {
            if (i == rv->page) return false;
            rvSetPage(rv, i);
            return true;
        }
    }
    rvSetPage(rv, rv->page_count - 1);
    return true;
}

bool rvJumpPercent(ReaderView *rv, int percent)
{
    if (!rv) return false;
    const int p = rvPageForPercent(rv, percent);
    if (p == rv->page) return false;
    rvSetPage(rv, p);
    return true;
}

bool rvJumpToChapter(ReaderView *rv, int chapter)
{
    if (!rv || rv->page_count <= 0) return false;
    if (chapter < 0) chapter = 0;
    if (chapter >= rv->chapter_count) chapter = rv->chapter_count - 1;
    for (int i = 0; i < rv->page_count; i++) {
        if (rv->pages[i].chapter >= chapter) {
            if (i == rv->page) return false;
            rvSetPage(rv, i);
            return true;
        }
    }
    rvSetPage(rv, rv->page_count - 1);
    return true;
}

/* ---------------- image page decode ---------------- */
void rvPreload(ReaderView *rv)
{
    if (!rv) return;
    if (rv->page < 0 || rv->page >= rv->page_count) return;
    const Page *pg = &rv->pages[rv->page];
    if (!pg->is_image) return;
    if (rv->img.ok && rv->img_page == rv->page) return;
    if (rv->img_failed && rv->img_page == rv->page) return;

    freePageTexture(rv);
    size_t size = 0;
    uint8_t *bytes = bookReadImage(rv->book, pg->image, &size);
    if (!bytes || size == 0) {
        free(bytes);
        rv->img_failed = true;
        rv->img_page = rv->page;
        appLog("rv: image %d read failed", (int)pg->image);
        return;
    }
    int max_dim = rv->top_wrap_w > (rv->top_h - rv->top_y) ? rv->top_wrap_w
                                                           : (rv->top_h - rv->top_y);
    /* one texel per displayed pixel is enough: the image is drawn at most at
     * content size; this keeps JPEG DCT decoding at 1/2 scale (4x fewer pixels
     * than 1/1) which is the difference between ~1s and ~0.3s on the old 3DS */
    max_dim += max_dim / 8;
    if (max_dim < 384) max_dim = 384;
    if (max_dim > 768) max_dim = 768;
    Rgb565Image im;
    memset(&im, 0, sizeof(im));
    uint64_t t0 = svcGetSystemTick();
    const bool ok = imgDecodeRgb565(bytes, size, max_dim, &im);
    free(bytes);
    if (!ok || !im.pixels) {
        imgFree(&im);
        rv->img_failed = true;
        rv->img_page = rv->page;
        appLog("rv: image %d decode failed", (int)pg->image);
        return;
    }
    const bool texok = rdTextureFromRgb565(im.pixels, im.w, im.h, &rv->img);
    appLog("rv: image %d %dx%d tex %s %llums px=%04X,%04X,%04X,%04X",
           (int)pg->image, im.w, im.h, texok ? "ok" : "fail",
           (unsigned long long)((svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000)),
           im.pixels ? im.pixels[0] : 0,
           (im.w * im.h > 1 && im.pixels) ? im.pixels[1] : 0,
           (im.w * im.h > 2 && im.pixels) ? im.pixels[im.w] : 0,
           (im.w * im.h > 3 && im.pixels) ? im.pixels[im.w + 1] : 0);
    imgFree(&im);
    rv->img_page = rv->page;
    rv->img_failed = !texok;
}

/* ---------------- drawing ---------------- */
static void sanitizeLine(char *dst, size_t cap, const char *src, uint32_t bytes)
{
    size_t o = 0;
    uint32_t i = 0;
    while (i < bytes && o + 1 < cap) {
        const unsigned char c = (unsigned char)src[i];
        if (c == 0x01 || c == 0x02 || c == '\n' || c == '\r') { i++; continue; }
        dst[o++] = (char)c;
        i++;
    }
    dst[o] = 0;
}

/* draw one screen chunk of the page; (x,y) = first line top-left, wrap_w must
 * be the same width used when this chunk was paginated */
static void drawTextChunk(ReaderView *rv, uint32_t start, uint32_t end,
                          int max_lines, float x, float y, int wrap_w)
{
    if (start >= end || max_lines <= 0) return;
    size_t len = 0;
    const char *t = bookText(rv->book, &len);
    if (!t) return;
    if (end > len) end = (uint32_t)len;
    if (start >= end) return;
    textSetSize(rv->font_px);
    uint32_t pos = start;
    int drawn = 0;
    char buf[RV_MAX_LINE_BUF];
    /* v1.5 bookmark selection: translucent accent box behind every line that
     * intersects the highlighted byte range (whole line box, before the text).
     * v1.6 light theme: soft lavender tint instead of the old amber. */
    const bool hl = rv->hl_start != 0xFFFFFFFFu && rv->hl_end > rv->hl_start;
    const uint32_t hl_start = rv->hl_start;
    const uint32_t hl_end = rv->hl_end;
    while (pos < end && drawn < max_lines) {
        const uint32_t stop = nextLine(rv, t, end, pos, wrap_w, NULL);
        if (stop <= pos) break;
        if (hl && pos < hl_end && stop > hl_start)
            rdRect(x, y, (float)wrap_w, (float)rv->line_h,
                   C2D_Color32(122, 138, 214, 90));   /* TH_ACCENT @ ~35% */
        sanitizeLine(buf, sizeof(buf), t + pos, stop - pos);
        if (buf[0]) textDraw(buf, x, y, TH_INK);
        y += (float)rv->line_h;
        pos = stop;
        drawn++;
    }
}

/* compact header: chapter title on the left, page/pct on the right */
static void drawHeader(ReaderView *rv)
{
    const char *title = rvChapterTitle(rv);
    char right[64];
    if (rvPageIsImage(rv))
        snprintf(right, sizeof(right), "%d/%d 插图", rv->page + 1, rv->page_count);
    else
        snprintf(right, sizeof(right), "%d/%d  %d%%", rv->page + 1,
                 rv->page_count, rvPercent(rv));

    textSetSize(12);
    /* v1.6 light theme: cream header band with a thin card line separator */
    rdRect(0, 0, (float)rv->top_w, RV_HEADER_H, TH_BG_DEEP);
    rdHLine(0, RV_HEADER_H - 1, (float)rv->top_w, TH_CARD_LINE);

    const float right_w = textWidth(right);
    const float avail = (float)rv->top_w - 14.0f - right_w;
    char tbuf[128];
    int cut = textUtf8Count(title);
    if (cut < 0) cut = 0;
    int bi = 0;
    const char *s = title;
    for (int i = 0; i < cut && *s; i++) {
        int n = textUtf8Len((unsigned char)*s);
        int bytes = 0;
        for (int k = 0; k < n; k++) { if (bi < (int)sizeof(tbuf) - 1) tbuf[bi++] = s[k]; bytes++; }
        s += n;
        if (bi > 0) {
            tbuf[bi] = 0;
            if (textWidth(tbuf) > avail) { tbuf[bi - bytes] = 0; break; }
        }
    }
    tbuf[bi] = 0;
    if (tbuf[0]) textDraw(tbuf, 6, 3, TH_INK);
    textDrawRight(right, (float)rv->top_w - 6, 3, TH_INK_DIM);
}

/* slim progress bar along the bottom edge of the top screen */
static void drawProgressBar(ReaderView *rv)
{
    const float y = (float)rv->top_h - 4.0f;
    const int pct = rvPercent(rv);
    /* v1.6 light theme: cream track, lavender fill, white tip marker */
    rdRect(0, y, (float)rv->top_w, 4.0f, TH_CARD_LINE);
    rdRect(0, y, (float)rv->top_w * (float)pct / 100.0f, 2.0f, TH_ACCENT);
    rdVLine((float)rv->top_w * (float)pct / 100.0f, y, 4.0f, TH_WHITE);
}

static void drawImagePage(ReaderView *rv)
{
    const float ix = 4.0f;
    const float iy = (float)RV_HEADER_H + 2.0f;
    const float iw = (float)rv->top_w - 8.0f;
    const float ih = (float)rv->top_h - iy - RV_PROGRESS_H - 2.0f;
    if (rv->img.ok && rv->img_page == rv->page) {
        rdImageColorContain(rdTextureImage(&rv->img), ix, iy, iw, ih, 1.0f);
        return;
    }
    textSetSize(14);
    const char *msg;
    if (rv->img_failed) msg = "插图读取失败";
    else if (rv->img_page == rv->page) msg = "正在载入插图…";
    else msg = "插图";
    const float tw = textWidth(msg);
    textDraw(msg, ix + (iw - tw) * 0.5f, iy + ih * 0.5f, TH_INK_DIM);
}

void rvDrawTop(ReaderView *rv)
{
    if (!rv) return;
    /* v1.6: paper for text pages, slightly deeper cream behind illustrations */
    const bool img_page = rvPageIsImage(rv);
    rdRect(0, 0, (float)rv->top_w, (float)rv->top_h,
           img_page ? TH_BG : TH_PAPER);
    if (img_page) {
        drawImagePage(rv);
    } else if (rv->page >= 0 && rv->page < rv->page_count) {
        const Page *pg = &rv->pages[rv->page];
        drawTextChunk(rv, pg->top_start, pg->top_end, pg->lines_top,
                      (float)rv->top_x, (float)rv->top_y, rv->top_wrap_w);
    }
    drawHeader(rv);
    drawProgressBar(rv);
}

/* draw the text continuation on the bottom screen (hint footer: ui_reader.c) */
void rvDrawBottom(ReaderView *rv)
{
    if (!rv) return;
    if (rv->single_top) return;   /* v1.7: MP3 player owns the bottom screen */
    const bool valid_page = rv->page >= 0 && rv->page < rv->page_count;
    rdRect(0, 0, (float)rv->bot_w, (float)rv->bot_h,
           (valid_page && rv->pages[rv->page].is_image) ? TH_BG : TH_PAPER);
    if (!valid_page) return;
    const Page *pg = &rv->pages[rv->page];
    if (pg->bot_end > pg->bot_start) {
        drawTextChunk(rv, pg->bot_start, pg->bot_end, pg->lines_bot,
                      (float)rv->bot_x, (float)rv->bot_y, rv->bot_wrap_w);
    } else if (pg->is_image) {
        /* image-only book (CBZ / image folder): show the page counter */
        char buf[64];
        textSetSize(16);
        snprintf(buf, sizeof(buf), "%d / %d", rv->page + 1, rv->page_count);
        textDrawCenter(buf, (float)rv->bot_w * 0.5f,
                       (float)(rv->bot_h - RV_HINTS_H) * 0.5f - 16.0f,
                       TH_INK_DIM);
        textSetSize(12);
        textDrawCenter("插图页 · A/B 或划动翻页", (float)rv->bot_w * 0.5f,
                       (float)(rv->bot_h - RV_HINTS_H) * 0.5f + 8.0f, TH_MUTED);
    }
}
