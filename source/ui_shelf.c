/*
 * ui_shelf.c - bookshelf screen.
 *
 * v1.2 adds a two-level browser:
 *   level 1 (category view)  : folders on the SD card (or book-title series in
 *                              "书名" mode), shown as category cards. Boot does
 *                              NOT parse book metadata for this view, so a big
 *                              library shows its categories immediately.
 *   level 2 (book shelf)     : the classic wooden shelf with the books of the
 *                              selected category (covers loaded lazily).
 *
 * Performance rule: covers are NOT decoded for the whole library. Only the
 * currently selected book's cover is loaded/decoded (after a short selection
 * debounce) and cached to SD, so scrolling the shelf never stalls the old 3DS.
 */
#include "app.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHELF_TOPBAR_H 22.0f
#define SHELF_PLANK_H  7.0f
#define SHELF_COL_PITCH 56.0f
#define SHELF_ROW_PITCH 68.0f
#define SHELF_FIRST_Y  26.0f

#define CAT_COLS     2
#define CAT_ROWS     4
#define CAT_PER_PAGE (CAT_COLS * CAT_ROWS)
#define CAT_CARD_W   182.0f
#define CAT_CARD_H   46.0f
#define CAT_X0       12.0f
#define CAT_Y0       28.0f
#define CAT_XPITCH   194.0f
#define CAT_YPITCH   52.0f

#define MENU_ITEMS 8
#define MENU_X     20.0f
#define MENU_Y     10.0f      /* panel top edge: must fit the 240px bottom screen */
#define MENU_W     280.0f
#define MENU_ROW_H 24.0f
#define MENU_HEADER_H 20.0f
#define MENU_HINT_H   14.0f

static Thumb  s_thumb;
static int    s_thumb_index = -1;
static int    s_thumb_state;      /* 0 none 1 pending 2 loading 3 ready 4 failed */
static uint64_t s_thumb_sel_ms;
static int    s_meta_index = -1;  /* fast-scanned entry refined lazily */
static bool   s_menu_open;
static int    s_menu_sel;

/* cached reading progress of the selected book: reading progress.txt every
 * frame would mean a FAT access per frame on the old 3DS */
static int        s_prog_index = -1;
static bool       s_prog_ok;
static BookProgress s_prog;

/* START-menu label of the "continue last reading" shortcut (refreshed on
 * every shelf enter; never reads progress.txt while the menu is drawn). */
static char       s_continue_label[64] = "继续上次阅读";

/* ---------------- v1.5 bookmark list view ---------------- */
#define BM_TOP_ROW_H   36.0f
#define BM_TOP_Y0      28.0f
#define BM_TOP_VISIBLE 5    /* (240 - 28 - 4) / 36 = 5.7 -> 5 rows per page */

static int s_bm_order[BOOKMARK_MAX];   /* display order (book title, page) */
static int s_bm_count;

static int bookmarkCmp(int ia, int ib)
{
    const Bookmark *a = &g_app.bookmarks.items[ia];
    const Bookmark *b = &g_app.bookmarks.items[ib];
    const int c = libNaturalCompare(a->book_title, b->book_title);
    if (c)
        return c;                       /* grouped by book title            */
    if (a->created_ms != b->created_ms) /* newest bookmark first within book */
        return (a->created_ms > b->created_ms) ? -1 : 1;
    if (a->page != b->page)
        return a->page - b->page;
    return ia - ib;
}

/* Rebuild the display order; the in-memory list stays in file order. */
static void bookmarkOrderBuild(void)
{
    s_bm_count = g_app.bookmarks.count;
    if (s_bm_count > BOOKMARK_MAX)
        s_bm_count = BOOKMARK_MAX;
    if (s_bm_count < 0)
        s_bm_count = 0;
    for (int i = 0; i < s_bm_count; i++)
        s_bm_order[i] = i;
    for (int i = 1; i < s_bm_count; i++) {
        const int key = s_bm_order[i];
        int j = i - 1;
        while (j >= 0 && bookmarkCmp(s_bm_order[j], key) > 0) {
            s_bm_order[j + 1] = s_bm_order[j];
            j--;
        }
        s_bm_order[j + 1] = key;
    }
    if (g_app.bookmark_index >= s_bm_count)
        g_app.bookmark_index = s_bm_count - 1;
    if (g_app.bookmark_index < 0)
        g_app.bookmark_index = 0;
    if (g_app.bookmark_scroll > g_app.bookmark_index)
        g_app.bookmark_scroll = g_app.bookmark_index;
    if (g_app.bookmark_index >= g_app.bookmark_scroll + BM_TOP_VISIBLE)
        g_app.bookmark_scroll = g_app.bookmark_index - BM_TOP_VISIBLE + 1;
    if (g_app.bookmark_scroll < 0)
        g_app.bookmark_scroll = 0;
}

/* ---------------- small helpers ---------------- */
static uint64_t nowMs(void) { return svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000); }

static const uint32_t kSpinePalette[10] = {
    TH_RGBA(214, 168, 168, 255), TH_RGBA(168, 190, 214, 255),
    TH_RGBA(178, 208, 178, 255), TH_RGBA(226, 200, 152, 255),
    TH_RGBA(196, 176, 214, 255), TH_RGBA(214, 168, 188, 255),
    TH_RGBA(152, 204, 200, 255), TH_RGBA(196, 188, 168, 255),
    TH_RGBA(168, 176, 214, 255), TH_RGBA(218, 184, 160, 255)};

static void slotPos(int page_pos, float *x, float *y)
{
    const int col = page_pos % SHELF_COLS;
    const int row = page_pos / SHELF_COLS;
    *x = 6.0f + (float)col * SHELF_COL_PITCH;
    *y = SHELF_FIRST_Y + (float)row * SHELF_ROW_PITCH;
}

static void spineMetrics(const BookMeta *m, float *w, float *h, uint32_t *color)
{
    const uint64_t hash = bookPathHash(m->path);
    *w = 13.0f + (float)(hash % 12u);          /* 13..24 px */
    *h = 50.0f + (float)((hash >> 9) % 15u);   /* 50..64 px */
    if (color) *color = kSpinePalette[(hash >> 17) % 10];
}

static void drawWrapped(const char *utf8, float x, float y, float maxw,
                        float line_h, int max_lines, uint32_t color)
{
    if (!utf8 || !utf8[0]) return;
    char line[256];
    const char *s = utf8;
    int li = 0;
    float w = 0.0f;
    int n = 0;
    line[0] = 0;
    while (*s && li < max_lines) {
        int bl = textUtf8Len((unsigned char)*s);
        if (bl <= 0) bl = 1;
        char cp[8];
        int k = 0;
        for (int i = 0; i < bl; i++) cp[k++] = *s;
        cp[k] = 0;
        const float cw = textWidth(cp);
        if (w + cw > maxw && n > 0) {
            line[n] = 0;
            textDraw(line, x, y + (float)li * line_h, color);
            li++;
            n = 0;
            w = 0.0f;
            line[0] = 0;
            if (li >= max_lines) break;
        }
        for (int i = 0; i < bl; i++) {
            if (n < (int)sizeof(line) - 1) line[n++] = *s;
            s++;
        }
        w += cw;
    }
    if (li < max_lines && n > 0) {
        line[n] = 0;
        textDraw(line, x, y + (float)li * line_h, color);
    }
}

/* shorten a long sdmc path for the bottom info panel */
static void displayPath(const char *path, char *out, size_t cap)
{
    const char *p = path ? path : "";
    if (!strncmp(p, "sdmc:/", 6)) p += 6;
    const size_t n = strlen(p);
    if (n > 58) {
        p += n - 58;
        while (*p && (((unsigned char)*p) & 0xC0) == 0x80) p++;
        snprintf(out, cap, "…%s", p);
    } else {
        snprintf(out, cap, "%s", p);
    }
}

/* ---------------- thumbnail state machine ---------------- */
static void thumbReset(int new_index)
{
    if (s_thumb.ok) thumbFree(&s_thumb);
    s_thumb_index = new_index;
    s_thumb_state = new_index >= 0 ? 1 : 0;
    s_thumb_sel_ms = nowMs();
    s_meta_index = -1;
}

/* Fast folder scans only use file names. When a book stays selected, refine its
 * display title/author from the real metadata (EPUB OPF / TXT first line). */
static bool metaNeedsPeek(const BookMeta *m)
{
    if (!m || m->kind == BOOK_IMAGES)
        return false;
    if (m->author[0])
        return false;   /* already refined */
    char base[BOOK_TITLE_MAX];
    const char *slash = strrchr(m->path, '/');
    const char *name = slash ? slash + 1 : m->path;
    snprintf(base, sizeof(base), "%s", name);
    char *dot = strrchr(base, '.');
    if (dot && dot != base)
        *dot = 0;
    return strcmp(base, m->title) == 0;
}

static void lazyMetaTick(void)
{
    if (g_app.cat_view || g_app.lib.count == 0)
        return;
    if (s_thumb_index < 0 || s_thumb_index >= g_app.lib.count)
        return;
    if (s_thumb_index == s_meta_index)
        return;
    if (s_thumb_state == 1 || s_thumb_state == 2)
        return;   /* let the cover decode finish first */
    s_meta_index = s_thumb_index;
    BookMeta *m = &g_app.lib.items[s_thumb_index];
    if (metaNeedsPeek(m) && libPeekBookMeta(m)) {
        s_prog_index = -1;   /* author/title changed -> refresh info panel */
        appLog("meta: refined '%s'", m->title);
    }
}

static void thumbTick(void)
{
    if (s_thumb_state != 1) return;
    if (nowMs() - s_thumb_sel_ms < 120) return;
    if (!g_app.cat_view &&
        (s_thumb_index < 0 || s_thumb_index >= g_app.lib.count)) return;
    s_thumb_state = 2;
    const BookMeta *m = &g_app.lib.items[s_thumb_index];
    if (thumbLoadCached(m->path, &s_thumb)) {
        s_thumb_state = 3;
        return;
    }
    if (thumbDecode(m->path, &s_thumb)) s_thumb_state = 3;
    else s_thumb_state = 4;
}

/* ========================================================================= */
/* category view (level 1)                                                   */
/* ========================================================================= */
static void drawFolderIcon(float x, float y, uint32_t color, bool all)
{
    rdRect(x, y + 3, 20, 14, color);
    rdRect(x + 2, y, 9, 4, color);
    rdRect(x + 4, y + 7, 12, 7, TH_CARD);
    if (all) {
        rdRect(x + 9, y + 9, 8, 2, color);
        rdRect(x + 9, y + 12, 6, 2, color);
    }
}

static void drawCategoryTop(void)
{
    rdVGradient(0, 0, 400, 240, TH_BG, TH_BG_DEEP);
    rdRect(0, 0, 400, 22, TH_CARD);
    rdHLine(0, 22, 400, TH_CARD_LINE);
    textSetSize(16);
    textDraw("轻书架 " APP_VERSION " · 分类", 10, 3, TH_ACCENT);
    const int n = g_app.cats.count;
    const int pages = (n + CAT_PER_PAGE - 1) / CAT_PER_PAGE;
    const int page = (n > 0) ? g_app.cat_index / CAT_PER_PAGE : 0;
    char right[128];
    if (n > 0)
        snprintf(right, sizeof(right), "%s分类 · %d 类 · %d/%d",
                 appCategoryModeName(), n, page + 1, pages > 0 ? pages : 1);
    else
        snprintf(right, sizeof(right), "%s分类", appCategoryModeName());
    textSetSize(12);
    textDrawRight(right, 392, 6, TH_INK_DIM);

    if (n <= 0) {
        textSetSize(16);
        textDrawCenter("正在准备分类…", 200, 110, TH_INK);
        return;
    }
    const int start = page * CAT_PER_PAGE;
    for (int i = 0; i < CAT_PER_PAGE; i++) {
        const int ci = start + i;
        if (ci >= n) break;
        const int col = i % CAT_COLS;
        const int row = i / CAT_COLS;
        const float x = CAT_X0 + (float)col * CAT_XPITCH;
        const float y = CAT_Y0 + (float)row * CAT_YPITCH;
        const BookCategory *c = &g_app.cats.items[ci];
        const bool sel = (ci == g_app.cat_index);
        if (sel) {
            rdRect(x - 2, y - 2, CAT_CARD_W + 4, CAT_CARD_H + 4,
                   C2D_Color32(122, 138, 214, 55));
            rdRect(x - 1, y - 1, CAT_CARD_W + 2, CAT_CARD_H + 2, TH_ACCENT);
        }
        rdRect(x, y, CAT_CARD_W, CAT_CARD_H,
               sel ? TH_TINT : TH_CARD);
        rdHLine(x, y, CAT_CARD_W, TH_CARD_LINE);
        drawFolderIcon(x + 10, y + 10,
                       (c->is_all || c->is_bookmark) ? TH_ACCENT_DIM : TH_ACCENT,
                       c->is_all);
        textSetSize(16);
        textDrawFit(c->name, x + 38, y + 5, CAT_CARD_W - 46,
                    sel ? TH_ACCENT : TH_INK);
        textSetSize(12);
        char sub[96];
        if (c->is_all)
            snprintf(sub, sizeof(sub), "扫描全部书库（可能较慢）");
        else if (c->is_bookmark)
            snprintf(sub, sizeof(sub), "共 %d 条书签", c->count);
        else if (c->count >= 0)
            snprintf(sub, sizeof(sub), "%d 本", c->count);
        else
            snprintf(sub, sizeof(sub), "进入后读取");
        textDrawFit(sub, x + 38, y + 27, CAT_CARD_W - 46, TH_INK_DIM);
        rdHLine(x + 2, y + CAT_CARD_H + 1, CAT_CARD_W - 4, TH_CARD_SHADOW);
    }
}

static void drawToastBottom(float w, float h)
{
    if (!g_app.toast[0]) return;
    const float y = h - 58.0f;
    rdRect(0, y, w, 18, TH_TOAST_BG);
    textSetSize(12);
    textDrawFit(g_app.toast, 8, y + 2, w - 16, TH_TOAST_INK);
}

static void drawCategoryBottom(void)
{
    const float w = 320.0f, h = 240.0f;
    rdVGradient(0, 0, w, h, TH_BG,
                TH_BG_DEEP);
    rdHLine(0, 0, w, TH_CARD_LINE);
    const int n = g_app.cats.count;
    if (n <= 0) {
        textSetSize(14);
        textDrawCenter("没有可显示的分类", 160, 90, TH_INK_DIM);
        return;
    }
    const int ci = (g_app.cat_index >= 0 && g_app.cat_index < n) ? g_app.cat_index : 0;
    const BookCategory *c = &g_app.cats.items[ci];
    const bool special = (c->key[0] == '@' && c->key[1] == '@');
    char line[BOOK_PATH_MAX + 40];

    textSetSize(12);
    textDraw("分类", 12, 10, TH_MUTED);
    textSetSize(18);
    textDrawFit(c->name, 12, 26, 296, TH_INK);

    textSetSize(12);
    if (c->is_all) {
        snprintf(line, sizeof(line), "范围：全部扫描目录");
    } else if (c->is_bookmark) {
        snprintf(line, sizeof(line), "范围：阅读时划线保存的书签（按书名分组）");
    } else if (g_app.cat_mode == 1 && !special) {
        snprintf(line, sizeof(line), "系列：%s", c->key);
    } else if (special) {
        snprintf(line, sizeof(line), "范围：未能归入系列的单本/书籍");
    } else {
        char sp[128];
        displayPath(c->key, sp, sizeof(sp));
        snprintf(line, sizeof(line), "路径：%s", sp);
    }
    textDrawFit(line, 12, 54, 296, TH_INK_DIM);

    textSetSize(14);
    if (c->is_all)
        snprintf(line, sizeof(line), "进入后统计所有书籍");
    else if (c->is_bookmark)
        snprintf(line, sizeof(line), "共 %d 条书签", c->count);
    else if (c->count >= 0)
        snprintf(line, sizeof(line), "共 %d 本", c->count);
    else
        snprintf(line, sizeof(line), "进入后扫描这个文件夹");
    textDraw(line, 12, 74, TH_ACCENT);

    textSetSize(12);
    snprintf(line, sizeof(line), "分类方式：%s分类 · 二级浏览", appCategoryModeName());
    textDraw(line, 12, 102, TH_INK_DIM);
    textDraw("START 菜单可切换「自动 / 文件夹」分类", 12, 122, TH_MUTED);

    rdRect(0, h - 30, w, 30, C2D_Color32(240, 234, 223, 240));
    textSetSize(12);
    textDrawFit("A 进入分类   ←→↑↓ 选择", 10, h - 28, 300, TH_INK_DIM);
    textDrawFit("X 重新扫描   START 菜单   SELECT 退出", 10, h - 14, 300,
                TH_INK_DIM);
    drawToastBottom(w, h);
}

/* ========================================================================= */
/* book shelf (level 2)                                                      */
/* ========================================================================= */
static void drawBook(int book_index)
{
    const int page_start = (g_app.shelf_index / SHELF_PER_PAGE) * SHELF_PER_PAGE;
    const int page_pos = book_index - page_start;
    if (page_pos < 0 || page_pos >= SHELF_PER_PAGE) return;
    const BookMeta *m = &g_app.lib.items[book_index];
    float sx, sy, sw, sh;
    uint32_t color = 0;
    slotPos(page_pos, &sx, &sy);
    spineMetrics(m, &sw, &sh, &color);
    const float plank_y = sy + 62.0f;
    const bool sel = (book_index == g_app.shelf_index);
    float y = plank_y - sh;
    if (sel) y -= 6.0f;
    const float x = sx + (SHELF_COL_PITCH - sw) * 0.5f;

    rdRect(x - 1.0f, plank_y - 2.0f, sw + 2.0f, 2.0f, C2D_Color32(199, 190, 176, 90));
    if (sel) {
        rdRect(x - 3.0f, y - 3.0f, sw + 6.0f, sh + 6.0f, C2D_Color32(122, 138, 214, 55));
        rdRect(x - 1.0f, y - 1.0f, sw + 2.0f, sh + 2.0f, TH_ACCENT);
    }
    rdRect(x, y, sw, sh, color);
    rdRect(x, y, 2.0f, sh, C2D_Color32(0, 0, 0, 18));
    rdHLine(x + 2.0f, y + 2.0f, sw - 4.0f, C2D_Color32(255, 255, 255, 150));
    rdHLine(x + 2.0f, y + sh - 4.0f, sw - 3.0f, C2D_Color32(0, 0, 0, 22));
    textSetSize(12);
    const int maxc = (int)((sh - 8.0f) / 13.0f);
    textDrawVertical(m->title, x + (sw - 12.0f) * 0.5f, y + 4.0f,
                     TH_INK, maxc);
}

static void drawBookShelfTop(void)
{
    rdVGradient(0, 0, 400, 240, TH_BG, TH_BG_DEEP);
    rdRect(0, 0, 400, 10, C2D_Color32(255, 255, 255, 120));

    for (int r = 0; r < SHELF_ROWS; r++) {
        const float py = SHELF_FIRST_Y + (float)r * SHELF_ROW_PITCH + 58.0f;
        rdRect(0, py, 400, SHELF_PLANK_H, TH_SHELF_DARK);
        rdVGradient(0, py, 400, SHELF_PLANK_H, TH_SHELF_LIGHT, TH_SHELF_WOOD);
        rdHLine(0, py, 400, TH_SHELF_DARK);
        rdRect(0, py + SHELF_PLANK_H, 400, 2, TH_CARD_SHADOW);
    }

    const int count = g_app.lib.count;
    if (count == 0) {
        textSetSize(16);
        textDrawCenter("这个分类里没有书", 200, 100, TH_INK);
        textSetSize(12);
        textDrawCenter("把 EPUB / TXT / CBZ 放进 SD 卡 /books 目录", 200, 126, TH_INK_DIM);
        textDrawCenter("按 B 返回分类，按 X 重新扫描", 200, 146, TH_ACCENT);
    } else {
        const int page_start = (g_app.shelf_index / SHELF_PER_PAGE) * SHELF_PER_PAGE;
        const int page_end = page_start + SHELF_PER_PAGE;
        for (int i = page_start; i < count && i < page_end; i++) drawBook(i);
    }

    rdRect(0, 0, 400, SHELF_TOPBAR_H, TH_CARD);
    rdHLine(0, SHELF_TOPBAR_H, 400, TH_CARD_LINE);
    textSetSize(16);
    textDraw("轻书架 " APP_VERSION, 10, 3, TH_ACCENT);
    textSetSize(12);
    char right[160];
    const int pages = (count + SHELF_PER_PAGE - 1) / SHELF_PER_PAGE;
    if (g_app.cats.count > 0 && g_app.cat_index >= 0 &&
        g_app.cat_index < g_app.cats.count) {
        const BookCategory *c = &g_app.cats.items[g_app.cat_index];
        snprintf(right, sizeof(right), "%s · %d 本 · %d/%d", c->name, count,
                 g_app.shelf_index / SHELF_PER_PAGE + 1, pages > 0 ? pages : 1);
    } else if (pages > 0) {
        snprintf(right, sizeof(right), "共 %d 本 · %d/%d", count,
                 g_app.shelf_index / SHELF_PER_PAGE + 1, pages);
    } else {
        snprintf(right, sizeof(right), "共 0 本");
    }
    textSetSize(12);
    textDrawFit(right, 120, 6, 272, TH_INK_DIM);
}

static void drawCoverPanel(void)
{
    const int count = g_app.lib.count;
    if (count == 0) return;
    const BookMeta *m = &g_app.lib.items[g_app.shelf_index];
    const float cx = 12.0f, cy = 30.0f, cw = 92.0f, ch = 128.0f;
    rdRect(cx - 2, cy - 2, cw + 4, ch + 4, C2D_Color32(240, 234, 223, 240));
    if (s_thumb_state == 3 && s_thumb.ok) {
        rdImageColorContain(rdTextureImage(&s_thumb.tex), cx, cy, cw, ch, 1.0f);
    } else {
        thumbDrawPlaceholder(cx, cy, cw, ch, m->title, m->author, bookKindName(m->kind));
        if (s_thumb_state == 1 || s_thumb_state == 2) {
            textSetSize(12);
            textDrawCenter("封面载入中…", cx + cw * 0.5f, cy + ch - 14.0f, TH_ACCENT);
        }
    }
    rdRect(cx - 2, cy - 2, cw + 4, 2, C2D_Color32(255, 255, 255, 150));
}

static void drawBookInfo(void)
{
    const int count = g_app.lib.count;
    if (count == 0) {
        textSetSize(12);
        textDrawCenter("把小说文件放到 SD 卡 /books 目录后按 X 扫描", 160, 90, TH_INK_DIM);
        return;
    }
    const BookMeta *m = &g_app.lib.items[g_app.shelf_index];
    textSetSize(16);
    drawWrapped(m->title, 116, 32, 190, 20, 2, TH_INK);
    int ty = 76;
    textSetSize(12);
    if (m->author[0]) {
        char buf[160];
        snprintf(buf, sizeof(buf), "作者：%s", m->author);
        drawWrapped(buf, 116, (float)ty, 188, 15, 1, TH_INK_DIM);
        ty += 17;
    }
    char sizebuf[32];
    if (m->file_size > 0) {
        formatBytes(m->file_size, sizebuf, sizeof(sizebuf));
    } else {
        snprintf(sizebuf, sizeof(sizebuf), "%s", "目录");
    }
    char meta[160];
    snprintf(meta, sizeof(meta), "%s · %s", bookKindName(m->kind), sizebuf);
    textDraw(meta, 116, (float)ty, TH_INK_DIM);
    ty += 17;

    BookProgress bp;
    if (s_prog_index != g_app.shelf_index) {
        s_prog_index = g_app.shelf_index;
        s_prog_ok = bookProgressLoad(m->path, &s_prog);
    }
    bp = s_prog;
    if (s_prog_ok) {
        char pbuf[64];
        snprintf(pbuf, sizeof(pbuf), "已读 %d%% · 第 %d 页", bp.percent,
                 bp.page + 1);
        textDraw(pbuf, 116, (float)ty, TH_ACCENT);
        rdRect(116, ty + 17, 188, 5, TH_CARD_SHADOW);
        rdRect(116, ty + 17, 188.0f * (float)bp.percent / 100.0f, 5, TH_ACCENT);
    } else {
        textDraw("尚未阅读", 116, (float)ty, TH_MUTED);
    }

    /* open button */
    rdRect(116, 150, 88, 24, TH_ACCENT);
    textSetSize(14);
    textDrawCenter("开始阅读", 160, 154, TH_WHITE);
    textSetSize(12);
    if (g_app.cats.count > 0) {
        char cat[160];
        snprintf(cat, sizeof(cat), "B 返回分类");
        textDraw(cat, 116, 182, TH_MUTED);
    } else if (g_app.shelf_index > 0) {
        textDraw("A 阅读", 116, 182, TH_MUTED);
    }
}

static void shelfMenuLabels(const char **items, char *modeitem, size_t cap,
                            char *mp3item, size_t mp3cap)
{
    snprintf(modeitem, cap, "分类方式：%s", appCategoryModeName());
    snprintf(mp3item, mp3cap, "MP3 同步模式：%s", appMp3SyncOn() ? "开" : "关");
    items[0] = modeitem;
    items[1] = s_continue_label;
    items[2] = "重新扫描";
    items[3] = "WiFi 传书（扫码）";
    items[4] = mp3item;
    items[5] = "关于 轻书架";
    items[6] = "退出程序";
    items[7] = "关闭菜单";
}

static void drawShelfMenu(void)
{
    char modeitem[64];
    char mp3item[64];
    const char *items[MENU_ITEMS];
    shelfMenuLabels(items, modeitem, sizeof(modeitem), mp3item, sizeof(mp3item));

    const float w = 320.0f, h = 240.0f;
    const float panel_h = MENU_HEADER_H + 2.0f + MENU_ITEMS * MENU_ROW_H + MENU_HINT_H;
    rdRect(MENU_X, MENU_Y, MENU_W, panel_h, TH_CARD);
    rdRect(MENU_X, MENU_Y, MENU_W, MENU_HEADER_H, TH_CARD_LINE);
    textSetSize(14);
    textDraw("书架菜单", MENU_X + 10, MENU_Y + 4, TH_ACCENT);
    textSetSize(12);
    textDraw("A 确定   B 关闭", MENU_X + MENU_W - 118, MENU_Y + 7, TH_INK_DIM);
    for (int i = 0; i < MENU_ITEMS; i++) {
        const float y = MENU_Y + MENU_HEADER_H + 2.0f + (float)i * MENU_ROW_H;
        if (i == s_menu_sel) {
            rdRect(MENU_X + 8, y - 4, MENU_W - 16, 26, C2D_Color32(122, 138, 214, 55));
            rdRect(MENU_X + 8, y - 4, 2, 26, TH_ACCENT);
        }
        textSetSize(14);
        textDrawFit(items[i], MENU_X + 20, y, MENU_W - 48,
                    i == s_menu_sel ? TH_ACCENT : TH_INK_DIM);
    }
    textSetSize(12);
    textDrawFit("自动=按书名分组 · WiFi=手机扫码传文件", MENU_X + 12,
                MENU_Y + panel_h - MENU_HINT_H + 1.0f, MENU_W - 24, TH_MUTED);
    (void)w;
    (void)h;
}

/* ========================================================================= */
/* bookmark list view (v1.5)                                                 */
/* ========================================================================= */
static void drawBookmarkTop(void)
{
    rdVGradient(0, 0, 400, 240, TH_BG, TH_BG_DEEP);
    rdRect(0, 0, 400, 22, TH_CARD);
    rdHLine(0, 22, 400, TH_CARD_LINE);
    textSetSize(16);
    textDraw("轻书架 " APP_VERSION " · 书签", 10, 3, TH_ACCENT);
    const int pages = s_bm_count > 0
                          ? (s_bm_count + BM_TOP_VISIBLE - 1) / BM_TOP_VISIBLE
                          : 1;
    char right[96];
    snprintf(right, sizeof(right), "共 %d 条 · %d/%d", s_bm_count,
             g_app.bookmark_index / BM_TOP_VISIBLE + 1, pages);
    textSetSize(12);
    textDrawRight(right, 392, 6, TH_INK_DIM);

    if (s_bm_count <= 0) {
        textSetSize(16);
        textDrawCenter("还没有书签", 200, 100, TH_INK);
        textSetSize(12);
        textDrawCenter("阅读时按 SELECT 键划线保存", 200, 126, TH_INK_DIM);
        return;
    }
    for (int i = 0; i < BM_TOP_VISIBLE; i++) {
        const int row = g_app.bookmark_scroll + i;
        if (row >= s_bm_count)
            break;
        const int bi = s_bm_order[row];
        const Bookmark *b = &g_app.bookmarks.items[bi];
        const float y = BM_TOP_Y0 + (float)i * BM_TOP_ROW_H;
        const bool sel = (row == g_app.bookmark_index);
        if (sel) {
            rdRect(6, y - 2, 388, BM_TOP_ROW_H - 2, TH_CARD_LINE);
            rdRect(6, y - 2, 3, BM_TOP_ROW_H - 2, TH_ACCENT);
        }
        textSetSize(14);
        textDrawFit(b->book_title, 16, y + 1, 296, sel ? TH_ACCENT : TH_INK);
        textSetSize(12);
        char pagebuf[40];
        snprintf(pagebuf, sizeof(pagebuf), "第 %d 页 · %d%%", b->page + 1,
                 b->percent);
        textDrawRight(pagebuf, 392, y + 3, TH_INK_DIM);
        textDrawFit(b->snippet, 16, y + 19, 368, TH_INK_DIM);
    }
}

static void drawBookmarkBottom(void)
{
    const float w = 320.0f, h = 240.0f;
    rdVGradient(0, 0, w, h, TH_BG,
                TH_BG_DEEP);
    rdHLine(0, 0, w, TH_CARD_LINE);
    rdRect(0, h - 30, w, 30, C2D_Color32(240, 234, 223, 240));
    if (s_bm_count <= 0) {
        textSetSize(14);
        textDrawCenter("书签文件夹是空的", 160, 90, TH_INK_DIM);
        textSetSize(12);
        textDrawCenter("阅读时按 SELECT：触屏划选，或 ↑↓ 选行 A 起点 B 终点", 160,
                       120, TH_MUTED);
        textDrawFit("B 返回分类   SELECT 退出", 10, h - 14, 300, TH_INK_DIM);
        drawToastBottom(w, h);
        return;
    }
    const int row = g_app.bookmark_index;
    const int bi = s_bm_order[row];
    const Bookmark *b = &g_app.bookmarks.items[bi];

    textSetSize(12);
    textDraw("书签", 12, 10, TH_MUTED);
    char idxbuf[64];
    snprintf(idxbuf, sizeof(idxbuf), "第 %d / %d 条", row + 1, s_bm_count);
    textDrawRight(idxbuf, 308, 10, TH_INK_DIM);

    textSetSize(16);
    drawWrapped(b->book_title, 12, 28, 296, 20, 2, TH_INK);

    textSetSize(14);
    char pagebuf[64];
    snprintf(pagebuf, sizeof(pagebuf), "第 %d 页 · 已读 %d%%", b->page + 1,
             b->percent);
    textDraw(pagebuf, 12, 76, TH_ACCENT);

    textSetSize(12);
    drawWrapped(b->snippet[0] ? b->snippet : "（无摘录）", 12, 102, 296, 16, 4,
                TH_INK_DIM);

    textSetSize(12);
    textDrawFit("A 打开书签   X 删除书签", 10, h - 28, 300, TH_INK_DIM);
    textDrawFit("B 返回分类   SELECT 退出", 10, h - 14, 300, TH_INK_DIM);
    drawToastBottom(w, h);
}

/* ========================================================================= */
/* draw entry points                                                         */
/* ========================================================================= */
void uiShelfDrawTop(void)
{
    if (g_app.bookmark_view) drawBookmarkTop();
    else if (g_app.cat_view) drawCategoryTop();
    else drawBookShelfTop();
}

void uiShelfDrawBottom(void)
{
    rdVGradient(0, 0, 320, 240, TH_BG,
                TH_BG_DEEP);
    rdHLine(0, 0, 320, TH_CARD_LINE);
    if (s_menu_open) {
        drawShelfMenu();
        return;
    }
    if (g_app.bookmark_view) {
        drawBookmarkBottom();
        return;
    }
    if (g_app.cat_view) {
        drawCategoryBottom();
        return;
    }
    drawCoverPanel();
    drawBookInfo();
    /* footer hints (two compact rows so the extra category controls fit) */
    rdRect(0, 210, 320, 30, C2D_Color32(240, 234, 223, 240));
    textSetSize(12);
    if (g_app.cats.count > 0) {
        textDrawFit("←→ 选择   A 阅读   B 返回分类", 10, 212, 300, TH_INK_DIM);
        textDrawFit("X 重新扫描   START 菜单   SELECT 退出", 10, 226, 300,
                    TH_INK_DIM);
    } else {
        textDrawFit("←→ 选择   A 阅读   X 重扫", 10, 212, 300, TH_INK_DIM);
        textDrawFit("START 菜单   SELECT 退出", 10, 226, 300, TH_INK_DIM);
    }
    drawToastBottom(320.0f, 240.0f);
}

/* ---------------- input helpers ---------------- */
static void moveSelection(int delta)
{
    if (g_app.lib.count == 0) return;
    int idx = g_app.shelf_index + delta;
    if (idx < 0) idx = g_app.lib.count - 1;
    if (idx >= g_app.lib.count) idx = 0;
    g_app.shelf_index = idx;
    thumbReset(idx);
}

static void moveCategory(int delta, bool row_move)
{
    const int n = g_app.cats.count;
    if (n <= 0) return;
    int idx = g_app.cat_index + delta;
    if (row_move) {
        if (idx < 0) return;
        if (idx >= n) return;
    } else {
        if (idx < 0) idx = n - 1;
        if (idx >= n) idx = 0;
    }
    g_app.cat_index = idx;
}

static void shelfOpenSelected(void)
{
    if (g_app.lib.count == 0) return;
    appOpenBook(g_app.shelf_index);
}

static void shelfMenuActivate(void)
{
    appLog("menu: item %d", s_menu_sel);
    switch (s_menu_sel) {
    case 0:
        s_menu_open = false;
        appToggleCategoryMode();
        break;
    case 1:
        s_menu_open = false;
        appContinueLastReading();
        break;
    case 2:
        s_menu_open = false;
        appRescan();
        break;
    case 3:
        /* v1.7: WiFi transfer screen (QR code + HTTP server) */
        s_menu_open = false;
        appEnterWifi();
        break;
    case 4:
        /* v1.7: MP3 sync-reading mode; keep the menu open so the label
         * flips between 开/关 immediately. */
        appToggleMp3Mode();
        break;
    case 5:
        appShowToast("轻书架 " APP_VERSION " · 自动分类 · 双屏连读 · WiFi 传书");
        s_menu_open = false;
        break;
    case 6:
        s_menu_open = false;
        appGoHome();
        break;
    default:
        s_menu_open = false;
        break;
    }
}

void uiShelfEnter(void)
{
    s_menu_open = false;
    s_menu_sel = 0;
    s_prog_index = -1;   /* progress may have changed in the reader */
    /* refresh the "continue last reading" menu label (one progress read) */
    {
        char lt[80];
        int lp = -1;
        if (appLastReadInfo(lt, sizeof(lt), &lp)) {
            if (lp >= 0)
                snprintf(s_continue_label, sizeof(s_continue_label),
                         "继续上次阅读（已读 %d%%）", lp);
            else
                snprintf(s_continue_label, sizeof(s_continue_label),
                         "继续上次阅读");
        } else {
            snprintf(s_continue_label, sizeof(s_continue_label),
                     "继续上次阅读");
        }
    }
    if (g_app.bookmark_view) {
        bookmarkOrderBuild();
        thumbReset(-1);
        return;
    }
    if (g_app.cat_view) {
        thumbReset(-1);
        if (g_app.cat_index < 0) g_app.cat_index = 0;
        if (g_app.cats.count > 0 && g_app.cat_index >= g_app.cats.count)
            g_app.cat_index = g_app.cats.count - 1;
        return;
    }
    /* restore selection to the last-read book when possible */
    if (g_app.prefs.last_path[0]) {
        for (int i = 0; i < g_app.lib.count; i++) {
            if (!strcmp(g_app.lib.items[i].path, g_app.prefs.last_path)) {
                g_app.shelf_index = i;
                break;
            }
        }
    }
    if (g_app.shelf_index >= g_app.lib.count) g_app.shelf_index = g_app.lib.count - 1;
    if (g_app.shelf_index < 0) g_app.shelf_index = 0;
    thumbReset(g_app.lib.count > 0 ? g_app.shelf_index : -1);
}

/* ---------------- touch ---------------- */
static void menuTouch(float lx, float ly)
{
    for (int i = 0; i < MENU_ITEMS; i++) {
        const float y = MENU_Y + MENU_HEADER_H + 2.0f + (float)i * MENU_ROW_H;
        if (lx >= MENU_X + 8 && lx <= MENU_X + MENU_W - 8 &&
            ly >= y - 4 && ly < y + 20) {
            s_menu_sel = i;
            shelfMenuActivate();
            return;
        }
    }
}

static void categoryTouch(float lx, float ly)
{
    const int n = g_app.cats.count;
    if (n <= 0) return;
    const int page = g_app.cat_index / CAT_PER_PAGE;
    const int start = page * CAT_PER_PAGE;
    for (int i = 0; i < CAT_PER_PAGE; i++) {
        const int ci = start + i;
        if (ci >= n) break;
        const int col = i % CAT_COLS;
        const int row = i / CAT_COLS;
        const float x = CAT_X0 + (float)col * CAT_XPITCH;
        const float y = CAT_Y0 + (float)row * CAT_YPITCH;
        if (uiHit(x, y, CAT_CARD_W, CAT_CARD_H, lx, ly)) {
            g_app.cat_index = ci;
            appEnterCategory(ci);
            return;
        }
    }
}

static void bookTouch(float lx, float ly)
{
    if (uiHit(116, 148, 92, 28, lx, ly)) shelfOpenSelected();
    else if (ly < 200 && lx < 110) {
        /* double-tap the cover panel to open the selected book */
        static int last_index = -1;
        static uint64_t last_ms;
        const uint64_t now = nowMs();
        if (last_index == g_app.shelf_index && now - last_ms < 450)
            shelfOpenSelected();
        last_index = g_app.shelf_index;
        last_ms = now;
    }
}

/* ---------------- update ---------------- */
static void shelfMenuUpdate(u32 down)
{
    if (down & KEY_DOWN) s_menu_sel = (s_menu_sel + 1) % MENU_ITEMS;
    if (down & KEY_UP) s_menu_sel = (s_menu_sel + MENU_ITEMS - 1) % MENU_ITEMS;
    if (down & KEY_A) shelfMenuActivate();
    if (down & (KEY_B | KEY_START)) s_menu_open = false;
}

void uiShelfUpdate(u32 down, u32 held, const touchPosition *touch)
{
    (void)held;
    if (s_menu_open) {
        shelfMenuUpdate(down);
        return;
    }

    const bool touched = touch && touch->px > 0;
    float lx = 0.0f, ly = 0.0f;
    const bool touch_ok = touched && rdTouchToLogical(touch, &lx, &ly);

    if (g_app.bookmark_view) {
        const int n = s_bm_count;
        if (down & KEY_UP) {
            if (g_app.bookmark_index > 0) g_app.bookmark_index--;
        }
        if (down & KEY_DOWN) {
            if (g_app.bookmark_index + 1 < n) g_app.bookmark_index++;
        }
        if (down & KEY_LEFT) g_app.bookmark_index = 0;
        if (down & KEY_RIGHT) g_app.bookmark_index = (n > 0) ? n - 1 : 0;
        if (down & KEY_A && n > 0) {
            appOpenBookmark(s_bm_order[g_app.bookmark_index]);
            return;
        }
        if (down & KEY_X && n > 0) {
            appDeleteBookmark(s_bm_order[g_app.bookmark_index]);
            bookmarkOrderBuild();
            return;
        }
        if (down & KEY_B) {
            appBackToCategories();
            return;
        }
        if (down & KEY_SELECT) appGoHome();
        if (g_app.bookmark_scroll > g_app.bookmark_index)
            g_app.bookmark_scroll = g_app.bookmark_index;
        if (g_app.bookmark_index >= g_app.bookmark_scroll + BM_TOP_VISIBLE)
            g_app.bookmark_scroll = g_app.bookmark_index - BM_TOP_VISIBLE + 1;
        if (g_app.bookmark_scroll < 0) g_app.bookmark_scroll = 0;
        return;
    }

    if (g_app.cat_view) {
        const int n = g_app.cats.count;
        if (down & KEY_LEFT) moveCategory(-1, false);
        if (down & KEY_RIGHT) moveCategory(1, false);
        if (down & KEY_UP) moveCategory(-CAT_COLS, true);
        if (down & KEY_DOWN) moveCategory(CAT_COLS, true);
        if (down & KEY_A && n > 0) appEnterCategory(g_app.cat_index);
        if (down & KEY_X) appRescan();
        if (down & KEY_START) { s_menu_open = true; s_menu_sel = 0; }
        if (down & KEY_SELECT) appGoHome();
        if (touch_ok) categoryTouch(lx, ly);
        return;
    }

    thumbTick();
    lazyMetaTick();

    if (down & KEY_LEFT) moveSelection(-1);
    if (down & KEY_RIGHT) moveSelection(1);
    if (down & KEY_UP) {
        const int idx = g_app.shelf_index - SHELF_COLS;
        if (idx >= 0) { g_app.shelf_index = idx; thumbReset(idx); }
    }
    if (down & KEY_DOWN) {
        const int idx = g_app.shelf_index + SHELF_COLS;
        if (idx < g_app.lib.count) { g_app.shelf_index = idx; thumbReset(idx); }
    }
    if (down & KEY_A) shelfOpenSelected();
    if (down & KEY_B && g_app.cats.count > 0) appBackToCategories();
    if (down & KEY_X) appRescan();
    if (down & KEY_START) { s_menu_open = true; s_menu_sel = 0; }
    if (down & KEY_SELECT) appGoHome();

    if (touch_ok) bookTouch(lx, ly);
}
