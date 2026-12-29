/*
 * ui_reader.c - reader screen: input, hint footer, START menu and TOC.
 * The actual page layout/drawing lives in reader_view.c.
 *
 * Dual-screen reading (v1.1): the page engine renders the first half of a page
 * on the top screen and the continuation on the bottom screen. This file draws
 * the bottom-screen hint footer (same style as the bookshelf footer), shows
 * toasts, and implements rotation-aware touch input:
 *   - swipe left  = next page      (logical coordinates, so the direction
 *   - swipe right = previous page   follows the reading rotation L/R)
 *   - tap left/right third = previous/next page, tap middle = open the menu
 */
#include "app.h"
#include "mp3_player.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum { RM_READ = 0, RM_MENU = 1, RM_TOC = 2, RM_BOOKMARK = 3 };

static int      s_mode;
static int      s_menu_sel;
static int      s_toc_sel;
static int      s_toc_scroll;
static int      s_img_wait;
static int      s_last_page;
static int      s_repeat_dir;
static uint64_t s_repeat_next;

/* touch gesture state (positions in logical bottom-screen coordinates) */
static bool     s_touching;
static float    s_touch_x0, s_touch_y0;
static float    s_touch_x, s_touch_y;
static uint64_t s_touch_start;

/* L/R handling: a single key rotates the screen, L+R pressed together opens
 * the reading menu (a small deferral lets the simultaneous press win over two
 * immediate rotations). */
static u32      s_rot_key;          /* pending KEY_L / KEY_R, 0 = none */
static uint64_t s_rot_pending_ms;
static bool     s_menu_hint_shown;
/* v1.7 MP3 player: edge-triggered touch on the bottom screen buttons */
static bool     s_mp3_touch_down;
/* v1.8 playlist: true while the current touch gesture belongs to the player
 * tap that opened the playlist overlay (its release must not be forwarded). */
static bool     s_mp3_gesture_consumed;

/* ---------------- v1.5 bookmark selection (SELECT key / stylus) ----------- */
/* The line table of the current page is cached when the mode is entered: no
 * page turn or relayout can happen while selecting, and the old 3DS should not
 * re-walk the page text on every touch frame. Cursor/anchor are line indices in
 * reading order (top-screen lines first, then bottom-screen lines). */
#define BM_MAX_LINES 64

typedef struct {
    uint32_t start, end;   /* byte range in the book text flow              */
    int      screen;       /* 0 = top screen, 1 = bottom screen              */
    float    x, y, w;      /* logical line box (w = wrap width)              */
} BmLine;

static BmLine s_bm_lines[BM_MAX_LINES];
static int    s_bm_count;
static int    s_bm_cursor;     /* line under the cursor                     */
static int    s_bm_anchor;     /* start line of the selection, -1 = unset   */
static bool   s_bm_touching;   /* stylus drag over a text line in progress  */
static bool   s_bm_finger_down;/* a touch session is active (anywhere)      */
static bool   s_bm_preview;    /* cursor/selection highlight is shown       */
static float  s_bm_line_h;

/* Same line pitch formula as reader_view.c's layoutAreas(). */
static float bmComputeLineH(void)
{
    const int f = g_app.prefs.font_px;
    textSetSize(f);
    float lh = ceilf(textLineHeight());
    if (lh < (float)f) lh = (float)f + 2.0f;
    return lh;
}

static void bmClearHighlight(void)
{
    if (g_app.rv) rvSetHighlight(g_app.rv, 0xFFFFFFFFu, 0);
}

/* Highlight the selected line range (just the cursor line until a start has
 * been set) so both screens show the selection preview. */
static void bmUpdateHighlight(void)
{
    if (!g_app.rv || s_bm_count <= 0) return;
    s_bm_preview = true;
    int a = (s_bm_anchor >= 0) ? s_bm_anchor : s_bm_cursor;
    int b = s_bm_cursor;
    if (a < 0) a = 0;
    if (b < 0) b = 0;
    if (a >= s_bm_count) a = s_bm_count - 1;
    if (b >= s_bm_count) b = s_bm_count - 1;
    if (a > b) { const int t = a; a = b; b = t; }
    rvSetHighlight(g_app.rv, s_bm_lines[a].start, s_bm_lines[b].end);
}

/* Snippet of the selected byte range for appSaveBookmark(): strip the 0x01
 * heading / 0x02 image markers and CR/LF, collapse whitespace runs to one
 * space, at most 80 UTF-8 bytes, never splitting a codepoint. */
static void bmSnippet(uint32_t start, uint32_t end, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!g_app.book || cap < 2) return;
    size_t len = 0;
    const char *t = bookText(g_app.book, &len);
    if (!t || len == 0) return;
    size_t b = (size_t)start;
    size_t e = (size_t)end;
    if (b > len) b = len;
    if (e > len) e = len;
    if (e <= b) return;
    size_t limit = cap - 1;
    if (limit > 80) limit = 80;
    size_t o = 0;
    bool pending_space = false;
    while (b < e && o < limit) {
        const unsigned char c = (unsigned char)t[b];
        if (c == 0x01 || c == 0x02 || c == '\n' || c == '\r' ||
            c == '\t' || c == ' ') {
            pending_space = (o > 0);
            b++;
            continue;
        }
        int n = textUtf8Len(c);
        if (n <= 0) n = 1;
        if ((size_t)n > e - b) n = (int)(e - b);
        if (pending_space) {
            if (o >= limit) break;
            out[o++] = ' ';
            pending_space = false;
        }
        if ((size_t)n > limit - o) break;
        memcpy(out + o, t + b, (size_t)n);
        o += (size_t)n;
        b += (size_t)n;
    }
    while (o > 0 && out[o - 1] == ' ') o--;
    out[o] = 0;
}

/* leave bookmark mode (cancel = no bookmark was stored) */
static void bmModeExit(bool cancel)
{
    bmClearHighlight();
    s_bm_anchor = -1;
    s_bm_touching = false;
    s_bm_finger_down = false;
    s_bm_preview = false;
    s_touching = false;
    s_repeat_dir = 0;
    s_repeat_next = 0;
    s_mode = RM_READ;
    appLog("bookmark: mode exit page=%d", rvPage(g_app.rv));
    if (cancel) appShowToast("已取消书签选择");
}

/* Store the current line selection and return to reading. */
static void bmSave(void)
{
    if (!g_app.rv || s_bm_count <= 0) {
        bmModeExit(true);
        return;
    }
    if (s_bm_anchor < 0) s_bm_anchor = s_bm_cursor;   /* B / tap without A */
    int a = s_bm_anchor;
    int b = s_bm_cursor;
    if (a < 0) a = 0;
    if (b < 0) b = 0;
    if (a >= s_bm_count) a = s_bm_count - 1;
    if (b >= s_bm_count) b = s_bm_count - 1;
    if (a > b) { const int t = a; a = b; b = t; }     /* swap start/end */
    const uint32_t start = s_bm_lines[a].start;
    const uint32_t end = s_bm_lines[b].end;
    char snippet[BOOKMARK_SNIPPET_MAX];
    bmSnippet(start, end, snippet, sizeof(snippet));
    if (appSaveBookmark(rvPage(g_app.rv), rvPercent(g_app.rv), start, end,
                        snippet)) {
        appShowToast("书签已保存");
        bmModeExit(false);
    } else {
        appShowToast("书签保存失败");
    }
}

static void bmModeEnter(void)
{
    ReaderView *rv = g_app.rv;
    if (!rv) return;
    if (rvPageIsImage(rv)) {
        appShowToast("插图页不能划线");
        return;
    }
    int n = rvPageLineCount(rv);
    if (n > BM_MAX_LINES) n = BM_MAX_LINES;
    s_bm_count = 0;
    for (int i = 0; i < n; i++) {
        BmLine ln;
        if (!rvPageLineInfo(rv, i, &ln.start, &ln.end, &ln.screen,
                            &ln.x, &ln.y, &ln.w))
            break;
        s_bm_lines[s_bm_count++] = ln;
    }
    if (s_bm_count <= 0) {
        appShowToast("本页没有可划线的文字");
        return;
    }
    bmClearHighlight();
    s_bm_cursor = 0;            /* reading order: first line of the page */
    s_bm_anchor = -1;
    s_bm_touching = false;
    s_bm_finger_down = false;
    s_bm_preview = false;       /* cursor box appears on the first move  */
    s_touching = false;
    s_repeat_dir = 0;
    s_repeat_next = 0;
    s_bm_line_h = bmComputeLineH();
    s_mode = RM_BOOKMARK;
    appLog("bookmark: mode enter page=%d", rvPage(g_app.rv));
    appShowToast("书签模式：A 起点 / B 终点 / SELECT 取消");
}

/* Nearest bottom-screen text line for a logical touch y. Only screen==1 lines
 * are touchable (the top screen is not a touch surface). `clamp` extends the
 * first/last line while dragging past the ends of the text block; a new press
 * is strict so touches on the header/footer start no selection. */
static int bmBottomLineAt(float ly, bool clamp)
{
    int first = -1;
    int last = -1;
    for (int i = 0; i < s_bm_count; i++) {
        if (s_bm_lines[i].screen != 1) continue;
        if (first < 0) first = i;
        last = i;
    }
    if (first < 0) return -1;
    for (int i = first; i <= last; i++) {
        if (s_bm_lines[i].screen != 1) continue;
        if (ly >= s_bm_lines[i].y - 2.0f &&
            ly < s_bm_lines[i].y + s_bm_line_h + 2.0f)
            return i;
    }
    if (!clamp) return -1;
    /* above the first / below the last line: clamp while still near the text
     * block, so dragging past the page end keeps extending the selection */
    const float top = s_bm_lines[first].y - 6.0f;
    const float bottom = s_bm_lines[last].y + s_bm_line_h + 6.0f;
    if (ly < top || ly > bottom) return -1;
    return ly < s_bm_lines[first].y ? first : last;
}

/* Stylus: press = anchor line, drag = extend, release = save immediately.
 * A touch that starts outside the bottom-screen text does nothing. */
static void bmTouch(const touchPosition *touch)
{
    float lx = 0.0f, ly = 0.0f;
    const bool valid = touch && touch->px > 0 &&
                       rdTouchToLogical(touch, &lx, &ly);
    (void)lx;
    if (valid) {
        if (!s_bm_finger_down) {
            s_bm_finger_down = true;
            const int hit = bmBottomLineAt(ly, false);
            if (hit < 0) return;            /* header / hint footer: ignore */
            s_bm_touching = true;
            s_bm_cursor = hit;
            s_bm_anchor = hit;
            bmUpdateHighlight();
        } else if (s_bm_touching) {
            const int hit = bmBottomLineAt(ly, true);
            if (hit >= 0 && hit != s_bm_cursor) {
                s_bm_cursor = hit;
                bmUpdateHighlight();
            }
        }
    } else if (s_bm_finger_down) {
        s_bm_finger_down = false;
        if (s_bm_touching) {
            s_bm_touching = false;
            bmSave();                        /* single tap = one-line range */
        }
    }
}

/* keys in bookmark mode: UP/DOWN = cursor, A = start, B = end + save,
 * SELECT/START = cancel. Page-turn / rotate keys are inactive here. */
static void bmKey(u32 down)
{
    if (down & (KEY_SELECT | KEY_START)) {
        bmModeExit(true);
        return;
    }
    if (down & KEY_UP) {
        if (s_bm_cursor > 0) s_bm_cursor--;
        bmUpdateHighlight();
    }
    if (down & KEY_DOWN) {
        if (s_bm_cursor < s_bm_count - 1) s_bm_cursor++;
        bmUpdateHighlight();
    }
    if (down & KEY_A) {
        s_bm_anchor = s_bm_cursor;
        bmUpdateHighlight();
    }
    if (down & KEY_B) {
        bmSave();
    }
}

/* endpoint marker: a thin accent bar left of the anchor / cursor line */
static void drawBmMarker(int line, bool bottom_screen, uint32_t color)
{
    if (s_bm_count <= 0 || line < 0 || line >= s_bm_count) return;
    const BmLine *ln = &s_bm_lines[line];
    if ((ln->screen == 1) != bottom_screen) return;
    rdRect(ln->x - 5.0f, ln->y, 2.0f, s_bm_line_h, color);
}

static void drawBmMarkers(bool bottom_screen)
{
    if (s_mode != RM_BOOKMARK || !s_bm_preview) return;
    if (s_bm_anchor >= 0 && s_bm_anchor != s_bm_cursor)
        drawBmMarker(s_bm_anchor, bottom_screen, TH_ACCENT_DIM);
    drawBmMarker(s_bm_cursor, bottom_screen, TH_ACCENT);
}

/* ---------------- helpers ---------------- */
static void applyLayout(int font, int rot)
{
    if (!g_app.rv) return;
    const uint32_t offset = rvCurrentOffset(g_app.rv);
    const int pct = rvPercent(g_app.rv);
    const int image = rvPageImageIndex(g_app.rv);   /* -1 for text pages */
    g_app.busy = true;
    appDrawBusy("正在重新排版…", 0);
    rvRelayout(g_app.rv, font, rot);
    g_app.busy = false;
    /* keep the exact reading position: the byte offset survives re-pagination,
     * illustrations are tracked by image index */
    int target;
    if (image >= 0) {
        target = rvPageForImage(g_app.rv, image);
        if (target < 0) target = rvPageForOffset(g_app.rv, offset);
    } else {
        target = rvPageForOffset(g_app.rv, offset);
    }
    if (target < 0) target = rvPageForPercent(g_app.rv, pct);
    rvSetPage(g_app.rv, target);
    if (g_app.prefs.font_px != font || g_app.prefs.rotation != rot) {
        g_app.prefs.font_px = font;
        g_app.prefs.rotation = rot;
        prefsSave(&g_app.prefs);
    }
    s_last_page = -1;
    s_img_wait = 1;
    s_touching = false;
    s_rot_key = 0;
}

static void closeReader(void)
{
    appLog("reader close: save progress");
    appSaveProgress(true);
    appLog("reader close: close book");
    appCloseBook();
    appLog("reader close: enter shelf");
    appEnterShelf();
    appLog("reader close: done");
}

static void openReaderMenu(void)
{
    /* v1.8: the playlist overlay is not drawn on top of the reader menu, so
       close it first (MP3 sync mode stays on, playback keeps running). */
    if (mp3PlaylistVisible()) mp3PlaylistClose();
    s_mode = RM_MENU;
    s_menu_sel = 0;
    s_touching = false;
    s_rot_key = 0;
}

/* v1.5 (user request, third revision): pressing L turns the screen to the
 * RIGHT (clockwise), R turns it to the LEFT (counter clockwise). */
static void rotateScreen(u32 key)
{
    if (appMp3PlayerVisible()) {
        appShowToast("MP3 同步模式固定横屏：先关闭 MP3 再旋转");
        return;
    }
    const int delta = (key == KEY_L) ? 90 : 270;
    applyLayout(g_app.prefs.font_px, (g_app.prefs.rotation + delta) % 360);
}

static int nextFont(int cur)
{
    static const int sizes[] = {12, 14, 16, 18, 20};
    for (int i = 0; i < 5; i++) {
        if (sizes[i] == cur) return sizes[(i + 1) % 5];
    }
    return 16;
}

static void menuActivate(void)
{
    if (!g_app.rv) return;
    appLog("reader menu: item %d", s_menu_sel);
    switch (s_menu_sel) {
    case 0:
        s_mode = RM_TOC;
        s_toc_sel = rvChapterIndex(g_app.rv);
        s_toc_scroll = s_toc_sel - 2;
        if (s_toc_scroll < 0) s_toc_scroll = 0;
        break;
    case 1:
        applyLayout(nextFont(g_app.prefs.font_px), g_app.prefs.rotation);
        break;
    case 2:
        applyLayout(g_app.prefs.font_px, 0);
        break;
    case 3:
        /* v1.7: toggle MP3 sync reading; the menu stays open so the label
         * flips immediately and the bottom screen switches to the player. */
        appToggleMp3Mode();
        break;
    default:
        closeReader();
        break;
    }
}

/* ---------------- top screen ---------------- */
void uiReaderDrawTop(void)
{
    if (!g_app.rv) return;
    rvDrawTop(g_app.rv);
    if (s_mode == RM_BOOKMARK) drawBmMarkers(false);
}

/* ---------------- bottom screen ---------------- */
static void drawHintFooter(float w, float h)
{
    /* v1.6 light theme: cream footer strip with a thin card line separator */
    rdRect(0, h - RV_HINTS_H, w, RV_HINTS_H, TH_BG_DEEP);
    rdHLine(0, h - RV_HINTS_H, w, TH_CARD_LINE);
    textSetSize(12);
    const char *hint;
    if (s_mode == RM_BOOKMARK) {
        if (s_bm_anchor >= 0)
            hint = "触屏划选 · B 保存书签 · SELECT 取消";
        else
            hint = "触屏划选 · ↑↓选行 A起点 B终点 SELECT取消";
    } else if (w < 280.0f) {
        /* portrait bottom screen (240 wide): drop the groups that do not fit */
        hint = "划动/A 翻页 L/R 旋转 X/Y 章 START 菜单 SELECT 书签";
    } else {
        hint = "划动/A 翻页 L/R 旋转 X/Y 章 L+R 菜单 SELECT 书签";
    }
    textDrawFit(hint, 10, h - RV_HINTS_H + 7, w - 20, TH_INK_DIM);
}

static void drawToast(float w, float h)
{
    if (!g_app.toast[0]) return;
    const float y = h - RV_HINTS_H - 20;
    /* v1.6: lavender toast with white ink */
    rdRect(0, y, w, 18, TH_TOAST_BG);
    textSetSize(12);
    textDrawFit(g_app.toast, 8, y + 2, w - 16, TH_TOAST_INK);
}

static void drawStatus(float w, float h)
{
    /* reading mode: page continuation + hint footer */
    rvDrawBottom(g_app.rv);
    if (s_mode == RM_BOOKMARK) drawBmMarkers(true);
    drawHintFooter(w, h);
    drawToast(w, h);
}

/* ---------------- v1.6 light panels (reader menu / TOC) ---------------- */
/* Full-screen cream backdrop plus a white card with a thin card-line border and
 * a 1px soft shadow under its bottom edge; the card has a cream header strip. */
#define PANEL_X      8.0f
#define PANEL_Y      6.0f
#define PANEL_HEAD_H 28.0f

static void drawCardPanel(float w, float h)
{
    const float cw = w - PANEL_X * 2.0f;
    const float ch = h - PANEL_Y * 2.0f;
    rdRect(0, 0, w, h, TH_BG);
    rdRect(PANEL_X, PANEL_Y, cw, ch, TH_CARD);
    rdRect(PANEL_X, PANEL_Y, cw, PANEL_HEAD_H, TH_BG_DEEP);
    rdHLine(PANEL_X, PANEL_Y + PANEL_HEAD_H, cw, TH_CARD_LINE);
    rdHLine(PANEL_X, PANEL_Y + ch, cw, TH_CARD_SHADOW);
    rdHLine(PANEL_X, PANEL_Y, cw, TH_CARD_LINE);
    rdHLine(PANEL_X, PANEL_Y + ch - 1.0f, cw, TH_CARD_LINE);
    rdVLine(PANEL_X, PANEL_Y, ch, TH_CARD_LINE);
    rdVLine(PANEL_X + cw - 1.0f, PANEL_Y, ch, TH_CARD_LINE);
}

static void drawMenu(float w, float h)
{
    char fontitem[64];
    char mp3item[64];
    snprintf(fontitem, sizeof(fontitem), "字号：%d px", g_app.prefs.font_px);
    snprintf(mp3item, sizeof(mp3item), "MP3 同步：%s（下屏播放器）",
             appMp3SyncOn() ? "开" : "关");
    const char *labels[5] = {"目录 / 章节跳转", fontitem, "屏幕方向复位",
                            mp3item, "返回书架"};

    drawCardPanel(w, h);
    textSetSize(16);
    textDraw("阅读菜单", PANEL_X + 12.0f, PANEL_Y + 6.0f, TH_ACCENT);
    textSetSize(12);
    textDrawRight("A 确定   B 关闭", w - PANEL_X - 10.0f, PANEL_Y + 10.0f,
                  TH_INK_DIM);

    for (int i = 0; i < 5; i++) {
        const float y = 36.0f + (float)i * 34.0f;
        if (i == s_menu_sel) {
            rdRect(14.0f, y - 5.0f, w - 28.0f, 30.0f, TH_TINT);
            rdRect(14.0f, y - 5.0f, 3.0f, 30.0f, TH_ACCENT);
        }
        textSetSize(15);
        textDrawFit(labels[i], 26.0f, y, w - 40.0f, TH_INK);
    }
    textSetSize(12);
    textDrawFit("提示：L+R 或 START 开菜单；L/R 旋转（MP3 模式固定横屏）", 12,
                h - 24, w - 24, TH_MUTED);
}

static void drawToc(float w, float h)
{
    ReaderView *rv = g_app.rv;
    const int n = rvChapterCount(rv);
    drawCardPanel(w, h);
    textSetSize(16);
    textDraw("目录", PANEL_X + 12.0f, PANEL_Y + 6.0f, TH_ACCENT);
    textSetSize(12);
    char buf[64];
    snprintf(buf, sizeof(buf), "共 %d 章", n);
    textDrawRight(buf, w - PANEL_X - 10.0f, PANEL_Y + 10.0f, TH_INK_DIM);

    if (n <= 0) {
        textSetSize(14);
        textDraw("本书没有可识别的目录", 24, 60, TH_INK_DIM);
        textDraw("可用 A/B 翻页或 X/Y 跳章", 24, 84, TH_MUTED);
        textSetSize(12);
        textDraw("B 返回菜单", 24, h - 22, TH_MUTED);
        return;
    }

    const int row_h = 22;
    const int visible = (int)((h - 78.0f) / row_h);
    if (s_toc_sel < s_toc_scroll) s_toc_scroll = s_toc_sel;
    if (s_toc_sel >= s_toc_scroll + visible) s_toc_scroll = s_toc_sel - visible + 1;
    if (s_toc_scroll < 0) s_toc_scroll = 0;

    const BookChapter *chs = bookChapters(g_app.book);
    const int cur = rvChapterIndex(rv);
    for (int i = 0; i < visible; i++) {
        const int ci = s_toc_scroll + i;
        if (ci >= n) break;
        const float y = 38.0f + (float)i * row_h;
        if (ci == s_toc_sel) {
            rdRect(14.0f, y - 3.0f, w - 28.0f, (float)row_h - 2.0f, TH_TINT);
            rdRect(14.0f, y - 3.0f, 3.0f, (float)row_h - 2.0f, TH_ACCENT);
        }
        textSetSize(14);
        const uint32_t color = (ci == cur) ? TH_ACCENT : TH_INK;
        char line[160];
        snprintf(line, sizeof(line), "%d. %s", ci + 1, chs[ci].title);
        textDraw(line, 26.0f, y, color);
    }
    textSetSize(12);
    textDraw("A 跳转   B 返回菜单   ↑↓ 滚动", 12, h - 22, TH_MUTED);
}

void uiReaderDrawBottom(void)
{
    if (!g_app.rv) return;
    const float w = rdLogW(), h = rdLogH();
    if (s_mode == RM_MENU) {
        drawMenu(w, h);
    } else if (s_mode == RM_TOC) {
        drawToc(w, h);
    } else if (appMp3PlayerVisible()) {
        /* v1.7: bottom screen = MP3 player, top screen keeps the novel */
        mp3DrawBottom();
        drawToast(w, h);
    } else {
        drawStatus(w, h);
    }
}

/* ---------------- input ---------------- */
/* tap zones of the reading screen (logical coordinates): left/right thirds turn
 * pages, the middle does nothing (the menu is opened with L+R or START) */
static void readerTap(float lx, float ly, float w, float h)
{
    (void)ly;
    (void)h;
    if (lx < w * 0.33f) {
        rvSetPage(g_app.rv, rvPage(g_app.rv) - 1);
    } else if (lx > w * 0.67f) {
        rvSetPage(g_app.rv, rvPage(g_app.rv) + 1);
    } else if (!s_menu_hint_shown) {
        s_menu_hint_shown = true;
        appShowToast("菜单：同时按 L+R（或 START）");
    }
}

/* Swipe: the delta is measured in logical bottom-screen coordinates, which are
 * derived from the physical touch by rdTouchToLogical() using the current
 * reading rotation. So "swipe left" always means "towards the end of the
 * text", no matter how the console is held (landscape or portrait). */
static void readerSwipe(float dx)
{
    if (fabsf(dx) < RV_SWIPE_MIN) return;
    rvSetPage(g_app.rv, rvPage(g_app.rv) + (dx < 0.0f ? 1 : -1));
}

/* menu / TOC screens keep the original instant-tap behaviour */
static void menuTouch(float lx, float ly, float h)
{
    (void)lx;
    (void)h;
    if (s_mode == RM_MENU) {
        for (int i = 0; i < 5; i++) {
            const float y = 36.0f + (float)i * 34.0f;
            if (ly >= y - 6 && ly < y + 26) { s_menu_sel = i; menuActivate(); return; }
        }
        return;
    }
    if (s_mode == RM_TOC) {
        const int n = rvChapterCount(g_app.rv);
        if (n <= 0) return;
        const int row_h = 22;
        const int visible = (int)((rdLogH() - 78.0f) / row_h);
        for (int i = 0; i < visible; i++) {
            const float y = 38.0f + (float)i * row_h;
            if (ly >= y - 4 && ly < y + row_h - 4) {
                const int ci = s_toc_scroll + i;
                if (ci < n) {
                    s_toc_sel = ci;
                    rvJumpToChapter(g_app.rv, ci);
                    s_mode = RM_READ;
                    s_last_page = -1;
                }
                return;
            }
        }
    }
}

static void handleTouch(const touchPosition *touch, uint64_t now)
{
    /* v1.7.1: the MP3 player owns the bottom screen. Forward press/move/release
     * so the progress bar can be dragged to seek; the release commits it.
     * v1.8: while the playlist overlay is open the same physical-coordinate
     * events go to the playlist (row tap / vertical swipe) instead. */
    if (s_mode == RM_READ && appMp3PlayerVisible()) {
        const bool playlist = mp3PlaylistVisible();
        if (touch && touch->px > 0) {
            if (!s_mp3_touch_down) {
                s_mp3_touch_down = true;
                s_mp3_gesture_consumed = false;
                if (playlist) {
                    mp3PlaylistHandleTouch((int)touch->px, (int)touch->py);
                } else {
                    mp3TouchDown((int)touch->px, (int)touch->py);
                    /* v1.8: the press opened the playlist.  The rest of this
                     * gesture belongs to the player tap that opened it — if
                     * the release were forwarded, it would hit the playlist's
                     * own 「列表」button and close the overlay again. */
                    if (mp3PlaylistVisible())
                        s_mp3_gesture_consumed = true;
                }
            } else if (!s_mp3_gesture_consumed) {
                if (playlist)
                    mp3PlaylistHandleTouch((int)touch->px, (int)touch->py);
                else
                    mp3TouchMove((int)touch->px, (int)touch->py);
            }
        } else if (s_mp3_touch_down) {
            s_mp3_touch_down = false;
            const bool consumed = s_mp3_gesture_consumed;
            s_mp3_gesture_consumed = false;
            if (!consumed) {
                if (playlist)
                    mp3PlaylistHandleTouch(0, 0);   /* px<=0: release/tap */
                else
                    mp3TouchUp(0, 0);   /* px<=0: release, commit preview */
            }
        }
        return;
    }
    s_mp3_touch_down = false;
    s_mp3_gesture_consumed = false;
    float lx = 0.0f, ly = 0.0f;
    const bool valid = touch && touch->px > 0 &&
                       rdTouchToLogical(touch, &lx, &ly);
    if (s_mode == RM_READ) {
        if (valid) {
            if (!s_touching) {
                s_touching = true;
                s_touch_start = now;
                s_touch_x0 = s_touch_x = lx;
                s_touch_y0 = s_touch_y = ly;
            } else {
                s_touch_x = lx;
                s_touch_y = ly;
            }
        } else if (s_touching) {
            s_touching = false;
            const float dx = s_touch_x - s_touch_x0;
            const float dy = s_touch_y - s_touch_y0;
            if (fabsf(dx) >= RV_SWIPE_MIN && fabsf(dx) > fabsf(dy)) {
                readerSwipe(dx);
            } else if (fabsf(dx) < 18.0f && fabsf(dy) < 18.0f &&
                       now - s_touch_start < 600) {
                readerTap(s_touch_x0, s_touch_y0, rdLogW(), rdLogH());
            }
        }
        return;
    }
    /* menu / TOC: react on press like before (one action per touch) */
    if (valid && s_touching == false) {
        s_touching = true;
        menuTouch(lx, ly, rdLogH());
    } else if (!valid) {
        s_touching = false;
    }
}

void uiReaderEnter(void)
{
    s_mode = RM_READ;
    s_menu_sel = 0;
    s_toc_sel = 0;
    s_toc_scroll = 0;
    s_img_wait = 1;
    s_last_page = -1;
    s_repeat_dir = 0;
    s_repeat_next = 0;
    s_touching = false;
    s_rot_key = 0;
    s_rot_pending_ms = 0;
    s_menu_hint_shown = false;
    s_bm_count = 0;
    s_bm_cursor = 0;
    s_bm_anchor = -1;
    s_bm_touching = false;
    s_bm_finger_down = false;
    s_bm_preview = false;
    s_bm_line_h = 0.0f;
    s_mp3_touch_down = false;
    s_mp3_gesture_consumed = false;
    if (mp3PlaylistVisible()) mp3PlaylistClose();   /* never inherit the overlay */
    g_app.busy = false;   /* defensive: never enter the reader in a busy state */
    if (appMp3PlayerVisible()) {
        if (g_app.prefs.rotation != 0)
            applyLayout(g_app.prefs.font_px, 0);   /* player needs landscape */
        appShowToast("MP3 同步阅读 · 点「列表」或 SELECT 选歌，A/B 翻页");
    } else {
        appShowToast("下屏左右滑动翻页 · 同时按 L+R 打开菜单");
    }
}

void uiReaderExit(void)
{
    rvSetProgress(NULL);
    bmClearHighlight();
    s_bm_count = 0;
    s_bm_anchor = -1;
    s_bm_touching = false;
    s_bm_finger_down = false;
    s_bm_preview = false;
    s_mode = RM_READ;
    s_touching = false;
    s_rot_key = 0;
    s_mp3_touch_down = false;
    s_mp3_gesture_consumed = false;
    if (mp3PlaylistVisible()) mp3PlaylistClose();
}

void uiReaderUpdate(u32 down, u32 held, const touchPosition *touch)
{
    ReaderView *rv = g_app.rv;
    if (!rv) return;
    const uint64_t now = appNowMs();

    /* v1.7: the MP3 player needs the landscape player panel; if the user
     * toggles MP3 mode while reading in portrait, reset the rotation once. */
    if (appMp3PlayerVisible() && g_app.prefs.rotation != 0) {
        applyLayout(g_app.prefs.font_px, 0);
        return;
    }

    /* v1.8: bottom-screen playlist overlay.  While it is open it owns the
     * bottom-screen input (A/B/UP/DOWN/LEFT/RIGHT/SELECT and the touch
     * surface); the top screen keeps showing the novel page and playback keeps
     * running.  START still opens the reading menu (which closes the overlay).
     * With the list closed, SELECT opens it instead of entering bookmark mode
     * (bookmarks stay on SELECT while MP3 sync mode is off). */
    if (s_mode == RM_READ && appMp3PlayerVisible()) {
        if (mp3PlaylistVisible()) {
            if (down && !mp3PlaylistHandleKey(down) && (down & KEY_START))
                openReaderMenu();
            handleTouch(touch, now);
            return;
        }
        if ((down & KEY_SELECT) && mp3PlaylistOpen())
            return;
    }

    /* v1.5 bookmark selection mode: fully modal, page drawing stays as it is */
    if (s_mode == RM_BOOKMARK) {
        bmKey(down);
        if (s_mode == RM_BOOKMARK) bmTouch(touch);
        return;
    }

    /* SELECT is the bookmark key now (return to the shelf via START menu) */
    if ((s_mode == RM_READ) && (down & KEY_SELECT)) {
        bmModeEnter();
        return;
    }

    if (s_mode == RM_READ) {
        /* Single L/R rotates the screen (L = turn right, R = turn left);
         * pressing L+R together opens the reading menu. The short deferral
         * below lets a simultaneous press win instead of two rotations. */
        if (s_rot_key) {
            if ((held & KEY_L) && (held & KEY_R)) {
                s_rot_key = 0;
                openReaderMenu();
            } else if (now - s_rot_pending_ms >= 120 || !(held & s_rot_key)) {
                const u32 key = s_rot_key;
                s_rot_key = 0;
                rotateScreen(key);
            }
        } else if (down & (KEY_L | KEY_R)) {
            if ((down & KEY_L) && (down & KEY_R)) {
                openReaderMenu();
            } else {
                s_rot_key = (down & KEY_L) ? KEY_L : KEY_R;
                s_rot_pending_ms = now;
            }
        } else if (down & KEY_START) {
            openReaderMenu();
        } else if (down & KEY_X) {
            if (rvJumpChapter(rv, 1)) appSaveProgress(false);
        } else if (down & KEY_Y) {
            if (rvJumpChapter(rv, -1)) appSaveProgress(false);
        } else {
            const u32 next_keys = KEY_A | KEY_RIGHT | KEY_DOWN;
            const u32 prev_keys = KEY_B | KEY_LEFT | KEY_UP;
            int dir = 0;
            if (down & next_keys) dir = 1;
            else if (down & prev_keys) dir = -1;
            else if ((held & next_keys) && s_repeat_dir == 1 && now >= s_repeat_next) dir = 1;
            else if ((held & prev_keys) && s_repeat_dir == -1 && now >= s_repeat_next) dir = -1;
            else if (!(held & (next_keys | prev_keys))) s_repeat_dir = 0;
            if (dir) {
                rvSetPage(rv, rvPage(rv) + dir);
                if (down) { s_repeat_dir = dir; s_repeat_next = now + 380; }
                else s_repeat_next = now + 90;
            }
        }
    } else if (s_mode == RM_MENU) {
        if (down & KEY_DOWN) s_menu_sel = (s_menu_sel + 1) % 5;
        if (down & KEY_UP) s_menu_sel = (s_menu_sel + 4) % 5;
        if (down & KEY_A) {
            menuActivate();
            /* v1.7.1 crash fix: the menu can close the book (返回书架), which
             * frees the ReaderView - never fall through with the stale rv. */
            if (!g_app.rv || g_app.screen != APP_SCREEN_READER) return;
        }
        if (down & (KEY_B | KEY_START)) { s_mode = RM_READ; s_touching = false; }
    } else {
        const int n = rvChapterCount(rv);
        if (down & KEY_DOWN) { if (s_toc_sel < n - 1) s_toc_sel++; }
        if (down & KEY_UP) { if (s_toc_sel > 0) s_toc_sel--; }
        if (down & KEY_A) {
            if (rvJumpToChapter(rv, s_toc_sel)) {
                s_mode = RM_READ;
                s_last_page = -1;
            }
        }
        if (down & (KEY_B | KEY_START)) { s_mode = RM_MENU; s_touching = false; }
    }

    handleTouch(touch, now);

    /* v1.7.1 crash fix: a touch on the reader menu can pick "返回书架", which
     * frees the ReaderView (closeReader -> appCloseBook).  Re-check the state
     * before the page bookkeeping below touches the cached rv pointer. */
    if (!g_app.rv || g_app.screen != APP_SCREEN_READER) return;
    rv = g_app.rv;

    /* page change bookkeeping + lazy image decode (one loading frame first) */
    const int page = rvPage(rv);
    if (page != s_last_page) {
        s_last_page = page;
        if (rvPageIsImage(rv)) s_img_wait = 1;
        appSaveProgress(false);
    }
    if (rvPageIsImage(rv) && !rvImageReady(rv)) {
        if (s_img_wait > 0) s_img_wait--;
        else rvPreload(rv);
    }
}
