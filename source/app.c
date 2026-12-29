/*
 * app.c - application core: boot, SD library/category scanning, busy/progress
 * screens, screen dispatch between bookshelf and reader, progress/settings
 * persistence, and the exit path (HOME/quit flag).
 *
 * v1.4: the default shelf mode is "自动分类" (automatic series folders): a fast
 * file-name scan of the SD library is grouped into one virtual folder per
 * recognised book series (魔女之旅 01/02/… -> 魔女之旅) and the books inside are
 * ordered by volume/title. Folder mode is still available from the START menu.
 */
#include "app.h"
#include "chibi.h"
#include "boot_intro.h"
#include "mp3_player.h"
#include "wifi_transfer.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

App g_app;

/* v1.7 boot: while the initial SD scan runs, the bottom screen keeps showing
 * the DSH-wallpaper poster (and the top screen the dark scan backdrop). */
static bool s_boot_poster;
static bool s_boot_art_ok;

/* ---------------- small utils ---------------- */
uint64_t appNowMs(void)
{
    return svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000);
}

void appLog(const char *fmt, ...)
{
    static char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    FILE *f = fopen(APP_LOG_PATH, "ab");
    if (!f) return;
    fprintf(f, "[%llu] %s\n", (unsigned long long)appNowMs(), buf);
    fclose(f);
}

void appShowToast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_app.toast, sizeof(g_app.toast), fmt, ap);
    va_end(ap);
    g_app.toast_until = appNowMs() + 3200;
    appLog("toast: %s", g_app.toast);
}

void uiEnsureDirs(void)
{
    mkdir("sdmc:/3ds", 0777);
    mkdir(APP_DATA_DIR, 0777);
    mkdir(APP_THUMB_DIR, 0777);
    mkdir(APP_DATA_DIR "/tmp", 0777);
}

void formatBytes(uint64_t bytes, char *out, size_t cap)
{
    if (bytes >= 1024ull * 1024ull * 1024ull)
        snprintf(out, cap, "%.1f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= 1024ull * 1024ull)
        snprintf(out, cap, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else if (bytes >= 1024ull)
        snprintf(out, cap, "%.0f KB", (double)bytes / 1024.0);
    else
        snprintf(out, cap, "%llu B", (unsigned long long)bytes);
}

const char *bookKindName(BookKind k)
{
    switch (k) {
    case BOOK_EPUB: return "EPUB";
    case BOOK_TXT: return "TXT";
    case BOOK_MOBI: return "MOBI";   /* v1.7.1 */
    default: return "漫画/图集";
    }
}

void uiTopBar(const char *title, const char *right, bool dark)
{
    rdRect(0, 0, rdLogW(), 22, dark ? C2D_Color32(16, 13, 11, 235)
                                   : C2D_Color32(243, 238, 230, 235));
    textSetSize(16);
    textDraw(title, 10, 3, dark ? TH_ACCENT : TH_INK);
    if (right) {
        textSetSize(12);
        textDrawRight(right, rdLogW() - 10, 6, dark ? TH_INK_DIM : TH_MUTED);
    }
}

void uiHintsBottom(const char *hints)
{
    if (!hints) return;
    rdRect(0, rdLogH() - 24, rdLogW(), 24, C2D_Color32(0, 0, 0, 120));
    textSetSize(12);
    textDraw(hints, 10, rdLogH() - 20, TH_INK_DIM);
}

/* ---------------- exit / HOME handling ---------------- */
void appRequestQuit(void)
{
    if (g_app.quit) return;
    g_app.quit = true;
    g_app.abort_op = true;
    appLog("exit requested");
}

/* Pump the APT loop from a blocking operation (scan / pagination): keeps the
 * HOME menu responsive and turns a pending close request into the quit flag.
 * Returns false when the app should stop working. */
bool appServiceHome(void)
{
    if (g_app.quit) return false;
    if (!aptMainLoop()) {
        appRequestQuit();
        return false;
    }
    return true;
}

bool appAbortRequested(void)
{
    return g_app.abort_op || g_app.quit;
}

/* ---------------- busy / progress screen ---------------- */
/* v1.7: operations that have no real percentage (the boot SD scan reports
 * books_found only) get a smooth time based fill; the chibi runner always sits
 * at the tip of the progress fill (left -> right). */
static uint64_t s_busy_anim_begin;
static uint64_t s_busy_anim_last;

static float appBusyAnimProgress(uint64_t now)
{
    if (!s_busy_anim_begin || now - s_busy_anim_last > 400)
        s_busy_anim_begin = now;   /* first call of a new busy operation */
    s_busy_anim_last = now;
    float p = (float)(now - s_busy_anim_begin) / 2200.0f;
    if (p < 0.02f) p = 0.02f;
    if (p > 0.92f) p = 0.92f;
    return p;
}

void appDrawBusy(const char *msg, int pct)
{
    static uint64_t last_ms;
    static int last_pct = -100;
    const uint64_t now = appNowMs();
    /* Keep the MP3 stream fed while a long pagination/scan owns the main loop
     * (appUpdate is not re-entered from here). Idle before mp3Init: no-op. */
    mp3Update();
    if (msg && last_ms && now - last_ms < 45 && pct >= 0 && pct - last_pct < 4)
        return;
    last_ms = now;
    last_pct = pct;

    const bool boot = s_boot_poster && s_boot_art_ok;
    const float prog = (pct >= 0) ? (float)(pct > 100 ? 100 : pct) / 100.0f
                                  : appBusyAnimProgress(now);

    rdSetRotation(0);
    rdFrameBegin();
    if (boot) {
        rdSceneTop(C2D_Color32(8, 14, 24, 255));
        bootIntroDrawScanBg();          /* 400x240 DSH wallpaper backdrop */
    } else {
        rdSceneTop(TH_BG);
    }
    if (textReady()) {
        if (!boot) {
            textSetSize(20);
            textDraw("轻书架", 16, 10, TH_ACCENT);
            textSetSize(12);
            textDraw(APP_VERSION, 158, 17, TH_INK_DIM);
        } else {
            textSetSize(12);
            textDraw("轻书架  " APP_VERSION, 14, 12,
                     C2D_Color32(150, 200, 235, 255));
        }
        textSetSize(boot ? 16 : 14);
        const char *m = msg ? msg : "请稍候…";
        textDrawCenter(m, 200.0f, 44.0f,
                       boot ? C2D_Color32(235, 245, 255, 255) : TH_INK);
    }

    /* runner track: chibi runs along the progress bar from left to right */
    const float bx = 50.0f, bw = 300.0f, by = boot ? 208.0f : 216.0f;
    if (!boot) {
        /* v1.6 light theme: pastel book spines frame the animation */
        static const uint32_t cols[6] = {
            TH_RGBA(214, 168, 168, 255), TH_RGBA(168, 190, 214, 255),
            TH_RGBA(178, 208, 178, 255), TH_RGBA(226, 200, 152, 255),
            TH_RGBA(196, 176, 214, 255), TH_RGBA(152, 204, 200, 255)};
        const float ground = 216.0f;
        rdRect(40, ground, 320, 2, TH_CARD_LINE);
        for (int i = 0; i < 3; i++) {
            const float sw = 9.0f + (float)i * 2.0f;
            const float sh = 34.0f + (float)i * 6.0f;
            const float lx = 30.0f + (float)i * 12.0f;
            rdRect(lx, ground - sh, sw, sh, cols[i]);
            rdRect(lx, ground - sh, sw, 2.0f, C2D_Color32(255, 255, 255, 150));
            const float rx = 370.0f - (float)i * 12.0f - sw;
            const float rh = 30.0f + (float)i * 5.0f;
            rdRect(rx, ground - rh, sw, rh, cols[3 + i]);
            rdRect(rx, ground - rh, sw, 2.0f, C2D_Color32(255, 255, 255, 150));
        }
        rdRect(160, by + 2, 80, 3, C2D_Color32(210, 203, 190, 130));
    } else {
        /* dark wallpaper look: faint depth line + corner brackets */
        rdRect(40, by + 2, 320, 2, C2D_Color32(40, 90, 130, 170));
        rdRect(10, 10, 18, 2, C2D_Color32(96, 196, 230, 160));
        rdRect(10, 10, 2, 18, C2D_Color32(96, 196, 230, 160));
        rdRect(372, 10, 18, 2, C2D_Color32(96, 196, 230, 160));
        rdRect(388, 10, 2, 18, C2D_Color32(96, 196, 230, 160));
    }

    rdRect(bx, by, bw, 8.0f,
           boot ? C2D_Color32(26, 44, 64, 235) : TH_CARD_LINE);
    const float fill = bw * prog;
    rdRect(bx, by, fill, 8.0f,
           boot ? C2D_Color32(96, 196, 230, 255) : TH_ACCENT);

    /* v1.8: the pixel-art run cycle plays over a fixed ~640 ms period, so a
     * higher frame count = smoother run instead of a slower one.  (v1.7 used a
     * hard-coded 85 ms per frame, which slowed the whole cycle down when the
     * sprite gained frames.) */
    int nrun = chibiRunFrameCount();
    if (nrun < 1) nrun = 1;
    const uint64_t run_cycle_ms = 640;
    const int frame =
        (int)(((now % run_cycle_ms) * (uint64_t)nrun) / run_cycle_ms);
    float nh = chibiNaturalHeight();
    if (nh < 1.0f) nh = 120.0f;
    float cx = bx + fill;
    if (cx < bx + 8.0f) cx = bx + 8.0f;
    if (cx > bx + bw) cx = bx + bw;
    chibiDraw(frame, cx, by - 1.0f, 116.0f / nh);

    if (textReady()) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%d%%", (int)(prog * 100.0f));
        textSetSize(12);
        textDrawRight(buf, 350.0f, by - 20.0f,
                      boot ? C2D_Color32(150, 200, 235, 255) : TH_INK_DIM);
    }

    rdSceneBottom(TH_BG_DEEP);
    if (boot) {
        bootIntroDrawPoster(msg ? msg : "正在扫描 SD 卡…");
    } else if (textReady()) {
        textSetSize(14);
        textDrawCenter("正在处理，请稍候…", 160, 92, TH_INK);
        textSetSize(12);
        if (pct >= 0)
            textDrawCenter("完成后会自动保存进度与书签", 160, 116, TH_INK_DIM);
        else
            textDrawCenter("首次扫描只读文件名，之后打开会更快", 160, 116,
                           TH_INK_DIM);
        textDrawCenter("轻书架 " APP_VERSION " · HOME 可返回主菜单", 160, 200,
                       TH_MUTED);
    }
    rdFrameEnd();
}

/* v1.7: when the boot scan finishes the chibi trips over / falls asleep at the
 * end of the progress bar for a moment before the shelf appears (~0.9 s), then
 * the app switches back to the light "cozy library" theme. */
static void appDrawScanDone(void)
{
    const uint64_t t0 = appNowMs();
    const int fallen = chibiFallenFrame();
    const int idle = chibiIdleFrame();
    float nh = chibiNaturalHeight();
    if (nh < 1.0f) nh = 120.0f;
    while (appNowMs() - t0 < 900) {
        const float prog = 1.0f;
        rdSetRotation(0);
        rdFrameBegin();
        if (s_boot_art_ok) {
            rdSceneTop(C2D_Color32(8, 14, 24, 255));
            bootIntroDrawScanBg();
        } else {
            rdSceneTop(TH_BG);
        }
        if (textReady()) {
            textSetSize(12);
            textDraw("轻书架  " APP_VERSION, 14, 12,
                     s_boot_art_ok ? C2D_Color32(150, 200, 235, 255) : TH_INK_DIM);
            textSetSize(18);
            textDrawCenter("扫描完成！", 200.0f, 44.0f,
                           s_boot_art_ok ? TH_ACCENT_DIM : TH_ACCENT);
            textSetSize(12);
            textDrawCenter("书架准备好啦", 200.0f, 70.0f,
                           s_boot_art_ok ? C2D_Color32(200, 220, 240, 200)
                                         : TH_INK_DIM);
        }
        const float bx = 50.0f, bw = 300.0f, by = 208.0f;
        rdRect(40, by + 2, 320, 2,
               s_boot_art_ok ? C2D_Color32(40, 90, 130, 170) : TH_CARD_LINE);
        rdRect(bx, by, bw, 8.0f,
               s_boot_art_ok ? C2D_Color32(26, 44, 64, 235) : TH_CARD_LINE);
        rdRect(bx, by, bw * prog, 8.0f,
               s_boot_art_ok ? C2D_Color32(96, 196, 230, 255) : TH_ACCENT);
        if (fallen >= 0)
            chibiDraw(fallen, bx + bw - 6.0f, by - 1.0f, 116.0f / nh);
        else if (idle >= 0)
            chibiDraw(idle, bx + bw - 6.0f, by - 1.0f, 116.0f / nh);
        if (textReady()) {
            textSetSize(12);
            textDrawRight("100%", 350.0f, by - 20.0f,
                          s_boot_art_ok ? C2D_Color32(150, 200, 235, 255)
                                        : TH_INK_DIM);
        }
        rdSceneBottom(TH_BG_DEEP);
        if (s_boot_art_ok)
            bootIntroDrawPoster("扫描完成 · 正在进入书架…");
        rdFrameEnd();
        gspWaitForVBlank();
    }
}

static const char *s_prog_title = "";

static void appProgressCb(int pct)
{
    if (!appServiceHome()) {
        g_app.abort_op = true;
        return;
    }
    static int shown;
    /* Only a handful of progress frames: drawing mid-pagination costs time on
     * the old 3DS and 100 frames would add seconds to a big TXT. */
    if (pct != 100 && pct < shown + 25) return;
    shown = pct;
    static char msg[256];
    snprintf(msg, sizeof(msg), "正在排版：%s", s_prog_title);
    appDrawBusy(msg, pct);
    /* appDrawBusy draws text at several sizes; restore the reader font so the
     * pagination measurement is not affected by the progress overlay. */
    textSetSize(g_app.prefs.font_px);
}

/* ---------------- library scan ---------------- */
static uint64_t s_scan_last_draw;
static bool scanCb(const ScanProgress *p, void *user)
{
    (void)user;
    if (!appServiceHome())
        return false;
    if (appNowMs() - s_scan_last_draw >= 120) {
        s_scan_last_draw = appNowMs();
        static char msg[192];
        snprintf(msg, sizeof(msg), "正在扫描 SD 卡…  已找到 %d 本", p->books_found);
        appDrawBusy(msg, -1);
    }
    return true;
}

const char *appCategoryModeName(void)
{
    return g_app.cat_mode == 1 ? "自动" : "文件夹";
}

/* ---------------- v1.5 bookmarks: category glue / fs self-test ------------ */
static int appFindCategoryKey(const char *key)
{
    if (!key || !key[0])
        return -1;
    for (int i = 0; i < g_app.cats.count; i++) {
        if (!strcmp(g_app.cats.items[i].key, key))
            return i;
    }
    return -1;
}

/* Keep the virtual "书签" category in sync with the loaded bookmark list: a
 * card is shown in the category list only while at least one bookmark exists.
 * The card is inserted just before "全部书籍" so that stays last. */
static void appBookmarkCategorySync(void)
{
    static int last_logged = -1;
    int ci = appFindCategoryKey("@@bookmark@@");
    int all = -1;
    for (int i = 0; i < g_app.cats.count; i++) {
        if (g_app.cats.items[i].is_all) {
            all = i;
            break;
        }
    }
    if (g_app.bookmarks.count <= 0) {
        if (ci >= 0) {
            for (int i = ci; i + 1 < g_app.cats.count; i++)
                g_app.cats.items[i] = g_app.cats.items[i + 1];
            g_app.cats.count--;
        }
        if (last_logged != 0) {
            last_logged = 0;
            appLog("bookmark: category n=0 removed");
        }
        return;
    }
    if (ci >= 0) {
        g_app.cats.items[ci].count = g_app.bookmarks.count;
        if (last_logged != g_app.bookmarks.count) {
            last_logged = g_app.bookmarks.count;
            appLog("bookmark: category n=%d", last_logged);
        }
        return;
    }
    if (g_app.cats.count >= BOOK_MAX_CATEGORIES)
        return;
    int at = (all >= 0) ? all : g_app.cats.count;
    for (int i = g_app.cats.count; i > at; i--)
        g_app.cats.items[i] = g_app.cats.items[i - 1];
    BookCategory *c = &g_app.cats.items[at];
    memset(c, 0, sizeof(*c));
    snprintf(c->name, sizeof(c->name), "书签");
    snprintf(c->key, sizeof(c->key), "@@bookmark@@");
    c->count = g_app.bookmarks.count;
    c->is_bookmark = 1;
    g_app.cats.count++;
    if (last_logged != g_app.bookmarks.count) {
        last_logged = g_app.bookmarks.count;
        appLog("bookmark: category n=%d cats=%d", last_logged, g_app.cats.count);
    }
}

/* Prove on the real device that atomic rewrites work (FatFS rename() used to
 * refuse to overwrite, which silently froze progress.txt/library.txt). */
static void appFsSelfTest(void)
{
    const char *p = APP_DATA_DIR "/.wtest";
    const bool create = docWriteFileAtomic(p, "a", 1);
    const bool overwrite = docWriteFileAtomic(p, "b", 1);
    remove(p);
    appLog("fs: atomic write create=%d overwrite=%d", create ? 1 : 0,
           overwrite ? 1 : 0);
}

/* Fill g_app.cats from the SD folder layout (fast: no book metadata parsed). */
static bool appBuildFolderCategories(void)
{
    g_app.cats.count = 0;
    if (!libScanCategories(&g_app.cats, NULL, NULL))
        return false;
    if (g_app.cats.count > 0)
        appBookmarkCategorySync();
    char names[448];
    size_t o = 0;
    names[0] = 0;
    for (int i = 0; i < g_app.cats.count; i++) {
        int n = snprintf(names + o, sizeof(names) - o, "%s%s(%d)", i ? "|" : "",
                         g_app.cats.items[i].name, g_app.cats.items[i].count);
        if (n > 0)
            o += (size_t)n;
        if (o >= sizeof(names) - 48)
            break;
    }
    appLog("folder categories=%d: %s", g_app.cats.count, names);
    return true;
}

/* Build the auto-series categories: a fast file-name scan of every library root
 * followed by libBuildAutoCategories() (= one virtual folder per recognised
 * series). No full-book metadata parsing, so a 30-book library boots in well
 * under a second even on the old 3DS. Fills g_app.full_lib (all books) and
 * g_app.cats. */
static bool appBuildAutoCategories(void)
{
    const uint64_t t0 = appNowMs();
    g_app.full_lib.count = 0;
    g_app.busy = true;
    appDrawBusy("正在按书名自动分类…", -1);
    g_app.abort_op = false;
    const bool ok = libScanFastAll(&g_app.full_lib, scanCb, NULL);
    g_app.busy = false;
    const uint32_t scan_ms = (uint32_t)(appNowMs() - t0);
    if (!ok || g_app.quit)
        return false;
    libBuildAutoCategories(&g_app.full_lib, &g_app.cats);
    appBookmarkCategorySync();

    char names[448];
    size_t o = 0;
    names[0] = 0;
    for (int i = 0; i < g_app.cats.count; i++) {
        int n = snprintf(names + o, sizeof(names) - o, "%s%s(%d)",
                         i ? "|" : "", g_app.cats.items[i].name,
                         g_app.cats.items[i].count);
        if (n > 0)
            o += (size_t)n;
        if (o >= sizeof(names) - 64)
            break;
    }
    appLog("auto categories=%d: %s", g_app.cats.count, names);
    appLog("auto: books=%d cats=%d scan_ms=%u", g_app.full_lib.count,
           g_app.cats.count, (unsigned)scan_ms);

    /* Log the ordered book list of every series category (up to 40 titles) so
     * the acceptance tests can assert the classification + volume ordering. */
    for (int i = 0; i < g_app.cats.count; i++) {
        const BookCategory *c = &g_app.cats.items[i];
        if (c->is_all || c->is_bookmark || c->count <= 0)
            continue;
        libAutoCategoryBooks(&g_app.lib, &g_app.full_lib, &g_app.cats, c);
        char ord[1400];
        size_t oo = 0;
        ord[0] = 0;
        for (int b = 0; b < g_app.lib.count && b < 40; b++) {
            int n = snprintf(ord + oo, sizeof(ord) - oo, "%s%s", b ? "|" : "",
                             g_app.lib.items[b].title);
            if (n > 0)
                oo += (size_t)n;
            if (oo >= sizeof(ord) - 80)
                break;
        }
        appLog("auto: cat '%s' books=%d order=[%s]", c->name, c->count, ord);
    }
    g_app.lib.count = 0;
    return true;
}

static void appApplyRestoredCategory(void)
{
    g_app.cat_index = 0;
    if (g_app.cats.count <= 0)
        return;
    if (g_app.prefs.last_cat[0]) {
        for (int i = 0; i < g_app.cats.count; i++) {
            if (!strcmp(g_app.cats.items[i].key, g_app.prefs.last_cat)) {
                g_app.cat_index = i;
                return;
            }
        }
    }
}

/* Flat (v1.0-style) single-level shelf: scan every root recursively. */
static void appFlatScanToLib(void)
{
    g_app.busy = true;
    appDrawBusy("正在扫描 SD 卡…  /books  /novels", -1);
    g_app.abort_op = false;
    libScan(&g_app.lib, scanCb, NULL);
    g_app.busy = false;
}

static void appLoadInitialLibrary(void)
{
    g_app.cat_mode = g_app.prefs.cat_mode ? 1 : 0;
    g_app.cat_view = false;
    g_app.cat_index = 0;
    g_app.shelf_index = 0;

    if (g_app.cat_mode == 1) {
        if (appBuildAutoCategories()) {
            if (g_app.full_lib.count > 0 && g_app.cats.count > 0) {
                g_app.cat_view = true;
                appApplyRestoredCategory();
                appLog("boot: auto categories=%d books=%d", g_app.cats.count,
                       g_app.full_lib.count);
                return;
            }
        }
        if (g_app.quit)
            return;
    } else {
        if (appBuildFolderCategories() && g_app.cats.count > 0) {
            g_app.cat_view = true;
            appApplyRestoredCategory();
            appLog("boot: folder categories=%d", g_app.cats.count);
            return;
        }
        if (g_app.quit)
            return;
    }

    /* no books at all (or no sub-folders in folder mode): single-level shelf */
    appFlatScanToLib();
    libSave(&g_app.lib);
    g_app.cat_view = false;
    appLog("boot: flat library books=%d", g_app.lib.count);
}

/* Log the ordered titles of the current category (auto mode diagnostics). */
static void appLogAutoCategoryOrder(const BookCategory *cat)
{
    char ord[1400];
    size_t o = 0;
    ord[0] = 0;
    for (int b = 0; b < g_app.lib.count && b < 40; b++) {
        int n = snprintf(ord + o, sizeof(ord) - o, "%s%s", b ? "|" : "",
                         g_app.lib.items[b].title);
        if (n > 0)
            o += (size_t)n;
        if (o >= sizeof(ord) - 80)
            break;
    }
    appLog("auto: cat '%s' books=%d order=[%s]", cat->name, g_app.lib.count, ord);
}

void appEnterCategory(int index)
{
    if (index < 0 || index >= g_app.cats.count)
        return;
    BookCategory cat;
    memcpy(&cat, &g_app.cats.items[index], sizeof(cat));

    /* v1.5: the virtual bookmark category shows the bookmark list instead of a
     * book shelf (entries are grouped by book title in the shelf UI). */
    if (cat.is_bookmark) {
        g_app.busy = true;
        appDrawBusy("正在读取书签…", -1);
        bookmarksLoad(&g_app.bookmarks);
        g_app.busy = false;
        if (g_app.quit)
            return;
        g_app.bookmark_view = true;
        g_app.cat_view = false;
        g_app.bookmark_index = 0;
        g_app.bookmark_scroll = 0;
        g_app.cat_index = index;
        appBookmarkCategorySync();
        snprintf(g_app.prefs.last_cat, sizeof(g_app.prefs.last_cat), "%s",
                 cat.key);
        prefsSave(&g_app.prefs);
        uiShelfEnter();
        appLog("bookmark: view enter n=%d", g_app.bookmarks.count);
        if (g_app.bookmarks.count <= 0)
            appShowToast("还没有书签：阅读时按 SELECT 划线保存");
        return;
    }

    g_app.busy = true;
    appDrawBusy(cat.is_all ? "正在读取全部书籍…" : "正在读取分类…", -1);
    g_app.abort_op = false;
    const uint64_t t0 = appNowMs();
    bool ok = true;
    bool fast = false;
    if (g_app.cat_mode == 1) {
        libAutoCategoryBooks(&g_app.lib, &g_app.full_lib, &g_app.cats, &cat);
        fast = true;
    } else {
        ok = libScanCategoryFast(&g_app.lib, &cat, scanCb, NULL);
        fast = true;
    }
    g_app.busy = false;
    const uint32_t scan_ms = (uint32_t)(appNowMs() - t0);
    if (g_app.quit)
        return;
    if (!ok) {
        appShowToast("扫描被取消");
        return;
    }
    g_app.cat_index = index;
    g_app.cat_view = false;
    g_app.cats.items[index].count = g_app.lib.count;   /* now known */
    snprintf(g_app.prefs.last_cat, sizeof(g_app.prefs.last_cat), "%s", cat.key);
    prefsSave(&g_app.prefs);

    g_app.shelf_index = 0;
    for (int i = 0; i < g_app.lib.count; i++) {
        if (!strcmp(g_app.lib.items[i].path, g_app.prefs.last_path)) {
            g_app.shelf_index = i;
            break;
        }
    }
    uiShelfEnter();
    appLog("category: open '%s' books=%d scan_ms=%u fast=%d", cat.name,
           g_app.lib.count, (unsigned)scan_ms, fast ? 1 : 0);
    if (g_app.cat_mode == 1)
        appLogAutoCategoryOrder(&cat);
    if (g_app.lib.count == 0)
        appShowToast("分类「%s」里没有书", cat.name);
}

void appBackToCategories(void)
{
    if (g_app.cats.count <= 0)
        return;
    g_app.bookmark_view = false;
    g_app.cat_view = true;
    appBookmarkCategorySync();
    uiShelfEnter();
    appLog("category: back view (cats=%d)", g_app.cats.count);
}

/* Find a category index by its key ("@@single@@" etc. included). */
static int appFindCategoryByKey(const char *key)
{
    if (!key || !key[0])
        return -1;
    for (int i = 0; i < g_app.cats.count; i++) {
        if (!strcmp(g_app.cats.items[i].key, key))
            return i;
    }
    return -1;
}

void appRescan(void)
{
    g_app.abort_op = false;
    if (g_app.cat_view) {
        g_app.busy = true;
        appDrawBusy("正在重新扫描分类…", -1);
        bool ok;
        if (g_app.cat_mode == 1) {
            ok = appBuildAutoCategories();
        } else {
            ok = appBuildFolderCategories();
        }
        g_app.busy = false;
        if (g_app.quit)
            return;
        if (!ok) {
            appShowToast("扫描被取消");
            return;
        }
        if (g_app.cats.count == 0 ||
            (g_app.cat_mode == 1 && g_app.full_lib.count == 0)) {
            appFlatScanToLib();
            libSave(&g_app.lib);
            g_app.cat_view = false;
        } else {
            appApplyRestoredCategory();
        }
        uiShelfEnter();
        appShowToast("扫描完成：共 %d 类", g_app.cats.count);
    } else if (g_app.cat_mode == 1) {
        /* rebuild the whole auto classification, then reopen the same series */
        char oldkey[BOOK_PATH_MAX];
        oldkey[0] = 0;
        if (g_app.cat_index >= 0 && g_app.cat_index < g_app.cats.count)
            snprintf(oldkey, sizeof(oldkey), "%s",
                     g_app.cats.items[g_app.cat_index].key);
        g_app.busy = true;
        appDrawBusy("正在重新扫描分类…", -1);
        const bool ok = appBuildAutoCategories();
        g_app.busy = false;
        if (g_app.quit)
            return;
        if (!ok) {
            appShowToast("扫描被取消");
            return;
        }
        const int ci = appFindCategoryByKey(oldkey);
        if (ci >= 0) {
            appEnterCategory(ci);
        } else {
            g_app.cat_view = true;
            appApplyRestoredCategory();
            uiShelfEnter();
        }
        appShowToast("扫描完成：共 %d 类", g_app.cats.count);
    } else if (g_app.cat_index >= 0 && g_app.cat_index < g_app.cats.count) {
        appEnterCategory(g_app.cat_index);
        appShowToast("分类已更新：%d 本", g_app.lib.count);
    } else {
        appFlatScanToLib();
        libSave(&g_app.lib);
        uiShelfEnter();
        appShowToast("扫描完成：共 %d 本", g_app.lib.count);
    }
}

void appToggleCategoryMode(void)
{
    g_app.prefs.cat_mode = g_app.prefs.cat_mode ? 0 : 1;
    g_app.cat_mode = g_app.prefs.cat_mode;
    prefsSave(&g_app.prefs);
    g_app.abort_op = false;
    g_app.busy = true;
    appDrawBusy(g_app.cat_mode == 1 ? "正在按书名自动分类…" : "正在按文件夹整理分类…",
                -1);
    g_app.cats.count = 0;
    bool ok = (g_app.cat_mode == 1) ? appBuildAutoCategories()
                                    : appBuildFolderCategories();
    g_app.busy = false;
    if (g_app.quit)
        return;
    if (!ok) {
        appShowToast("扫描被取消");
        return;
    }
    if (g_app.cats.count > 0 &&
        (g_app.cat_mode == 0 || g_app.full_lib.count > 0)) {
        g_app.cat_view = true;
        appApplyRestoredCategory();
        uiShelfEnter();
        appShowToast("分类方式：%s（共 %d 类）", appCategoryModeName(),
                     g_app.cats.count);
    } else {
        appFlatScanToLib();
        libSave(&g_app.lib);
        g_app.cat_view = false;
        uiShelfEnter();
        appShowToast("SD 卡没有可分类的书，已使用单层书架");
    }
    appLog("category mode: %d cats=%d", g_app.cat_mode, g_app.cats.count);
}

/* ---------------- last-read book / continue reading ---------------- */
static int appFindBook(const Library *lib, const char *path)
{
    if (!lib || !path || !path[0])
        return -1;
    for (int i = 0; i < lib->count; i++) {
        if (!strcmp(lib->items[i].path, path))
            return i;
    }
    return -1;
}

static void appPathBaseNoExt(const char *path, char *out, size_t cap)
{
    const char *base = strrchr(path ? path : "", '/');
    base = base ? base + 1 : (path ? path : "");
    snprintf(out, cap, "%s", base);
    char *dot = strrchr(out, '.');
    if (dot && dot != out)
        *dot = 0;
}

bool appLastReadInfo(char *title, size_t cap, int *percent)
{
    if (title && cap)
        title[0] = 0;
    if (percent)
        *percent = -1;
    if (!g_app.prefs.last_path[0])
        return false;
    if (title && cap)
        appPathBaseNoExt(g_app.prefs.last_path, title, cap);
    BookProgress bp;
    if (bookProgressLoad(g_app.prefs.last_path, &bp) && percent)
        *percent = bp.percent;
    return true;
}

void appContinueLastReading(void)
{
    const char *want = g_app.prefs.last_path;
    if (!want[0]) {
        appShowToast("还没有阅读记录");
        return;
    }
    int idx = appFindBook(&g_app.lib, want);
    int cat_index = -1;

    if (idx < 0 && g_app.cat_mode == 1 && g_app.full_lib.count > 0) {
        const int f = appFindBook(&g_app.full_lib, want);
        if (f >= 0) {
            const int cid = g_app.full_lib.items[f].cat_id;
            if (cid >= 0 && cid < g_app.cats.count) {
                BookCategory cat;
                memcpy(&cat, &g_app.cats.items[cid], sizeof(cat));
                g_app.busy = true;
                appDrawBusy("正在打开上次阅读…", -1);
                libAutoCategoryBooks(&g_app.lib, &g_app.full_lib, &g_app.cats,
                                     &cat);
                g_app.busy = false;
                if (g_app.quit)
                    return;
                cat_index = cid;
                idx = appFindBook(&g_app.lib, want);
            }
        }
    }
    if (idx < 0 && g_app.cat_mode == 0 && g_app.cats.count > 0) {
        /* folder mode: enter the folder category that contains the book */
        int best = -1;
        size_t bestlen = 0;
        for (int i = 0; i < g_app.cats.count; i++) {
            const BookCategory *c = &g_app.cats.items[i];
            if (c->is_all || c->key[0] == '@')
                continue;
            const size_t kl = strlen(c->key);
            if (kl == 0 || kl <= bestlen)
                continue;
            if (!strncmp(want, c->key, kl) &&
                (want[kl] == '/' || want[kl] == 0)) {
                best = i;
                bestlen = kl;
            }
        }
        if (best >= 0) {
            appEnterCategory(best);
            idx = appFindBook(&g_app.lib, want);
            cat_index = best;
        }
    }
    if (idx < 0) {
        /* last resort: fast scan everything and open the book flat */
        g_app.busy = true;
        appDrawBusy("正在查找上次阅读的书…", -1);
        g_app.abort_op = false;
        g_app.full_lib.count = 0;
        const bool ok = libScanFastAll(&g_app.full_lib, scanCb, NULL);
        g_app.busy = false;
        if (g_app.quit)
            return;
        if (ok) {
            if (g_app.cat_mode == 1)
                libBuildAutoCategories(&g_app.full_lib, &g_app.cats);
            g_app.lib = g_app.full_lib;
            g_app.cat_view = false;
            idx = appFindBook(&g_app.lib, want);
        }
    }
    if (idx < 0) {
        appShowToast("找不到上次阅读的书（可能已从 SD 卡移除）");
        appLog("continue: last read not found: %s", want);
        return;
    }
    if (cat_index >= 0) {
        g_app.cat_index = cat_index;
        g_app.cat_view = false;
        snprintf(g_app.prefs.last_cat, sizeof(g_app.prefs.last_cat), "%s",
                 g_app.cats.items[cat_index].key);
        prefsSave(&g_app.prefs);
        uiShelfEnter();
    }
    g_app.shelf_index = idx;
    appLog("continue: last=%s index=%d", want, idx);
    appOpenBook(idx);
}

/* ---------------- v1.5 bookmarks: save / list / open / delete ------------ */
bool appSaveBookmark(int page, int percent, uint32_t start, uint32_t end,
                     const char *snippet)
{
    if (!g_app.book)
        return false;
    const BookMeta *m = bookMeta(g_app.book);
    if (!m)
        return false;
    Bookmark b;
    memset(&b, 0, sizeof(b));
    snprintf(b.path, sizeof(b.path), "%s", m->path);
    snprintf(b.book_title, sizeof(b.book_title), "%s", m->title);
    b.page = page < 0 ? 0 : page;
    b.percent = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    b.start = start;
    b.end = end;
    snprintf(b.snippet, sizeof(b.snippet), "%s", snippet ? snippet : "");
    const int idx = bookmarksAdd(&g_app.bookmarks, &b);
    if (idx < 0) {
        appLog("bookmark: save FAILED (list full)");
        appShowToast("书签已满（最多 256 条）");
        return false;
    }
    const bool ok = bookmarksSave(&g_app.bookmarks);
    appBookmarkCategorySync();
    appLog("bookmark: save page=%d start=%u end=%u n=%d ok=%d snippet=%.70s",
           b.page, (unsigned)b.start, (unsigned)b.end, g_app.bookmarks.count,
           ok ? 1 : 0, b.snippet);
    return ok;
}

int appBookmarkCount(void)
{
    return g_app.bookmarks.count;
}

void appShowBookmarks(void)
{
    bookmarksLoad(&g_app.bookmarks);
    appBookmarkCategorySync();
    g_app.bookmark_view = true;
    g_app.cat_view = false;
    g_app.bookmark_index = 0;
    g_app.bookmark_scroll = 0;
    uiShelfEnter();
    appLog("bookmark: view enter n=%d", g_app.bookmarks.count);
}

bool appDeleteBookmark(int index)
{
    if (index < 0 || index >= g_app.bookmarks.count)
        return false;
    char snippet[BOOKMARK_SNIPPET_MAX];
    snprintf(snippet, sizeof(snippet), "%s", g_app.bookmarks.items[index].snippet);
    if (!bookmarksRemoveAt(&g_app.bookmarks, index))
        return false;
    const bool ok = bookmarksSave(&g_app.bookmarks);
    appBookmarkCategorySync();
    appLog("bookmark: delete index=%d n=%d ok=%d snippet=%.60s", index,
           g_app.bookmarks.count, ok ? 1 : 0, snippet);
    appShowToast("已删除书签：%.50s", snippet);
    return ok;
}

bool appOpenBookmark(int index)
{
    if (index < 0 || index >= g_app.bookmarks.count)
        return false;
    Bookmark b;
    memcpy(&b, &g_app.bookmarks.items[index], sizeof(b));

    int idx = appFindBook(&g_app.lib, b.path);
    if (idx < 0 && g_app.cat_mode == 1 && g_app.full_lib.count > 0) {
        const int f = appFindBook(&g_app.full_lib, b.path);
        if (f >= 0) {
            const int cid = g_app.full_lib.items[f].cat_id;
            if (cid >= 0 && cid < g_app.cats.count) {
                BookCategory cat;
                memcpy(&cat, &g_app.cats.items[cid], sizeof(cat));
                g_app.busy = true;
                appDrawBusy("正在打开书签…", -1);
                libAutoCategoryBooks(&g_app.lib, &g_app.full_lib, &g_app.cats,
                                     &cat);
                g_app.busy = false;
                if (g_app.quit)
                    return false;
            } else {
                g_app.lib = g_app.full_lib;
            }
            idx = appFindBook(&g_app.lib, b.path);
        }
    }
    if (idx < 0) {
        g_app.busy = true;
        appDrawBusy("正在查找书签对应的书…", -1);
        g_app.abort_op = false;
        g_app.full_lib.count = 0;
        const bool ok = libScanFastAll(&g_app.full_lib, scanCb, NULL);
        g_app.busy = false;
        if (g_app.quit || !ok)
            return false;
        if (g_app.cat_mode == 1)
            libBuildAutoCategories(&g_app.full_lib, &g_app.cats);
        g_app.lib = g_app.full_lib;
        idx = appFindBook(&g_app.lib, b.path);
    }
    if (idx < 0) {
        appShowToast("书签对应的书已不在 SD 卡上");
        appLog("bookmark: open FAILED (book missing) path=%s", b.path);
        return false;
    }
    g_app.cat_view = false;
    g_app.shelf_index = idx;
    if (!appOpenBook(idx))
        return false;
    if (g_app.rv) {
        const int count = rvPageCount(g_app.rv);
        int page = -1;
        if (b.page >= 0 && b.page < count && count > 0)
            page = b.page;
        if (page < 0)
            page = rvPageForPercent(g_app.rv, b.percent);
        const int by_off = rvPageForOffset(g_app.rv, b.start);
        if (by_off > 0)
            page = by_off;
        rvSetPage(g_app.rv, page);
        rvSetHighlight(g_app.rv, b.start, b.end);
    }
    appShowToast("已定位到书签：%.60s", b.snippet);
    appLog("bookmark: open index=%d page=%d path=%s", index, b.page, b.path);
    return true;
}


/* ---------------- book open / close ---------------- */
bool appOpenBook(int index)
{
    if (index < 0 || index >= g_app.lib.count) return false;
    if (g_app.book) appCloseBook();
    const BookMeta *m = &g_app.lib.items[index];

    g_app.abort_op = false;
    g_app.busy = true;
    s_prog_title = m->title;
    static char msg[256];
    snprintf(msg, sizeof(msg), "正在打开：%s", m->title);
    appDrawBusy(msg, -1);
    appLog("open: %s", m->path);

    Book *b = bookOpen(m);
    if (!b) {
        g_app.busy = false;
        if (g_app.quit) return false;
        appShowToast("打开失败：%s", bookLastError());
        appLog("open failed: %s", bookLastError());
        return false;
    }
    g_app.abort_op = false;
    rvSetProgress(appProgressCb);
    const bool single_top = appMp3SyncOn() && mp3HasTracks();
    const int rot = single_top ? 0 : g_app.prefs.rotation;   /* player = landscape */
    ReaderView *rv = rvOpenMode(b, g_app.prefs.font_px, rot, single_top);
    if (single_top && g_app.prefs.rotation != 0) {
        g_app.prefs.rotation = 0;
        prefsSave(&g_app.prefs);
    }
    rvSetProgress(NULL);
    g_app.busy = false;
    if (g_app.quit) {
        if (rv) rvClose(rv);
        bookClose(b);
        return false;
    }
    if (!rv) {
        bookClose(b);
        appShowToast("排版失败：内存不足？");
        return false;
    }
    BookProgress bp;
    if (bookProgressLoad(m->path, &bp)) {
        const int count = rvPageCount(rv);
        /* prefer the exact saved page when it is consistent with the saved
         * percentage; otherwise fall back to the percentage (layout may have
         * changed since the last session). */
        int page = -1;
        if (bp.page >= 0 && bp.page < count && count > 1) {
            const int expect = (int)((int64_t)bp.page * 100 / (count - 1));
            if (expect - bp.percent >= -3 && expect - bp.percent <= 3) page = bp.page;
        }
        if (page < 0) page = rvPageForPercent(rv, bp.percent);
        rvSetPage(rv, page);
        appLog("progress: resume page=%d percent=%d (saved page=%d pct=%d)",
               rvPage(rv), rvPercent(rv), bp.page, bp.percent);
    } else {
        appLog("progress: none (new book)");
    }

    g_app.book = b;
    g_app.rv = rv;
    g_app.book_index = index;
    snprintf(g_app.prefs.last_path, sizeof(g_app.prefs.last_path), "%s", m->path);
    prefsSave(&g_app.prefs);
    g_app.screen = APP_SCREEN_READER;
    uiReaderEnter();
    if (single_top && !mp3IsPlaying())
        mp3TogglePlay();      /* v1.7: MP3 sync mode auto-starts with the book */
    appLog("open: ok pages=%d kind=%d single_top=%d", rvPageCount(rv),
           (int)bookKind(b), rvSingleTop(rv) ? 1 : 0);
    return true;
}

void appCloseBook(void)
{
    /* v1.7.1: breadcrumb logs - the real-device "data abort on 返回书架" crash
     * stopped right after the progress save, so log each teardown step. */
    if (g_app.rv) {
        appLog("close: rvClose begin pages=%d", rvPageCount(g_app.rv));
        rvClose(g_app.rv);
        g_app.rv = NULL;
        appLog("close: rvClose done");
    }
    if (g_app.book) {
        const BookMeta *m = bookMeta(g_app.book);
        appLog("close: bookClose begin title=%s", m ? m->title : "?");
        bookClose(g_app.book);
        g_app.book = NULL;
        appLog("close: bookClose done");
    }
    g_app.book_index = -1;
}

void appSaveProgress(bool force)
{
    if (!g_app.rv || !g_app.book) return;
    static uint64_t last;
    const uint64_t now = appNowMs();
    if (!force && now - last < 1500) return;
    last = now;
    const BookMeta *m = bookMeta(g_app.book);
    if (!m) return;
    BookProgress bp;
    bp.page = rvPage(g_app.rv);
    bp.percent = rvPercent(g_app.rv);
    const bool ok = bookProgressSave(m->path, &bp);
    snprintf(g_app.prefs.last_path, sizeof(g_app.prefs.last_path), "%s", m->path);
    g_app.prefs.last_percent = bp.percent;
    prefsSave(&g_app.prefs);
    appLog("progress: save page=%d percent=%d%s ok=%d", bp.page, bp.percent,
           force ? " (force)" : "", ok ? 1 : 0);
}

void appEnterShelf(void)
{
    appLog("shelf: enter begin screen=%d", (int)g_app.screen);
    if (g_app.screen == APP_SCREEN_READER) {
        uiReaderExit();
        appLog("shelf: uiReaderExit done");
    }
    appCloseBook();
    /* v1.7: MP3 sync mode is a reading companion; stop the track when the book
     * is closed (the mode preference itself is kept). */
    if (mp3IsPlaying()) {
        mp3Stop();
        appLog("shelf: mp3Stop done");
    }
    g_app.screen = APP_SCREEN_SHELF;
    uiShelfEnter();
    appLog("shelf: uiShelfEnter done");
    prefsSave(&g_app.prefs);
    appLog("shelf: prefs saved");
}

void appGoHome(void)
{
    appLog("home: save and return to HOME");
    appSaveProgress(true);
    prefsSave(&g_app.prefs);
    appRequestQuit();
}

/* ---------------- v1.7 MP3 sync mode / WiFi transfer ---------------- */
void appToggleMp3Mode(void)
{
    g_app.prefs.mp3_mode = g_app.prefs.mp3_mode ? 0 : 1;
    prefsSave(&g_app.prefs);
    const bool on = g_app.prefs.mp3_mode != 0;
    appLog("mp3: mode=%d tracks=%d playing=%d", on ? 1 : 0, mp3TrackCount(),
           mp3IsPlaying() ? 1 : 0);
    if (!on) {
        mp3Stop();
        appShowToast("MP3 同步阅读：关（恢复双屏连读）");
    } else if (!mp3HasTracks()) {
        appShowToast("MP3 模式已开：SD 卡没找到 MP3（可放 /music 或用 WiFi 传歌）");
    } else {
        appShowToast("MP3 同步阅读：开（下屏播放器，上屏继续阅读）");
    }
    if (g_app.rv) {
        rvSetSingleTop(g_app.rv, on);
        appSaveProgress(true);
    }
    if (on && g_app.rv && mp3HasTracks() && !mp3IsPlaying())
        mp3TogglePlay();
}

bool appMp3SyncOn(void)
{
    return g_app.prefs.mp3_mode != 0;
}

bool appMp3PlayerVisible(void)
{
    return g_app.screen == APP_SCREEN_READER && g_app.prefs.mp3_mode &&
           g_app.rv != NULL && mp3HasTracks();
}

void appEnterWifi(void)
{
    if (g_app.screen == APP_SCREEN_WIFI)
        return;
    if (g_app.screen == APP_SCREEN_READER) {
        appSaveProgress(true);
        uiReaderExit();
        appCloseBook();
    }
    g_app.screen = APP_SCREEN_WIFI;
    wifiTransferEnter();
    appLog("wifi: enter");
}

void appLeaveWifi(void)
{
    const int recv = wifiTransferReceivedCount();
    wifiTransferLeave();
    appLog("wifi: leave recv=%d", recv);
    appEnterShelf();
    if (recv > 0) {
        appShowToast("WiFi 收到 %d 个文件，正在刷新书架…", recv);
        mp3Rescan();
        appRescan();
    } else {
        appShowToast("WiFi 传书已关闭");
    }
}

/* ---------------- frame stats ---------------- */
void appFrameStats(void)
{
    g_app.frames++;
    const uint64_t now = appNowMs();
    if (g_app.fps_window_start == 0) {
        g_app.fps_window_start = now;
        g_app.fps_window_frames = 0;
        return;
    }
    g_app.fps_window_frames++;
    if (now - g_app.fps_window_start >= 1000) {
        g_app.fps = (uint32_t)((uint64_t)g_app.fps_window_frames * 1000 /
                               (now - g_app.fps_window_start));
        g_app.fps_window_start = now;
        g_app.fps_window_frames = 0;
    }
}

/* ---------------- boot / update / draw ---------------- */
bool appInit(void)
{
    memset(&g_app, 0, sizeof(g_app));
    g_app.book_index = -1;
    g_app.shelf_index = 0;

    uiEnsureDirs();
    prefsLoad(&g_app.prefs);
    g_app.bookmarks.count = 0;
    const bool bm_ok = bookmarksLoad(&g_app.bookmarks);
    appFsSelfTest();
    appLog("bookmarks: load ok=%d n=%d", bm_ok ? 1 : 0, g_app.bookmarks.count);
    rvSetProgress(appProgressCb);
    appLog("boot: BookShelf 3DS %s font=%d rot=%d cat_mode=%d", APP_VERSION,
           g_app.prefs.font_px, g_app.prefs.rotation, g_app.prefs.cat_mode);

    if (!textInit()) appLog("boot: textInit FAILED");

    /* v1.7 boot intro: DSH-wallpaper eye-opening animation on the top screen
     * and the wallpaper poster on the bottom screen. Any key skips it. */
    chibiInit();
    wifiTransferInit();
    s_boot_art_ok = bootIntroInit();
    if (s_boot_art_ok) {
        appLog("boot: intro start");
        const bool intro_done = bootIntroPlay();
        appLog("boot: intro done ok=%d", intro_done ? 1 : 0);
        if (!intro_done) {
            g_app.quit = true;
            return false;         /* HOME pressed during the intro */
        }
    } else {
        appLog("boot: intro textures missing (skipped)");
    }

    s_boot_poster = true;
    const uint64_t scan_begin = appNowMs();
    appLoadInitialLibrary();
    /* v1.7: keep the running-chibi scan animation visible for a moment even on
     * a fast SD card, so the "runs along the progress bar" intro is actually
     * seen before the chibi falls asleep and the shelf appears. */
    while (!g_app.quit && appNowMs() - scan_begin < 1400) {
        if (!appServiceHome())
            break;
        appDrawBusy(NULL, -1);
        gspWaitForVBlank();
    }
    if (!g_app.quit)
        appDrawScanDone();        /* chibi falls asleep at the end of the bar */
    s_boot_poster = false;
    if (s_boot_art_ok) {
        bootIntroExit();
        s_boot_art_ok = false;
    }
    if (g_app.quit)
        return false;

    /* v1.7 best-effort subsystems (no MP3 / no network must never break boot) */
    mp3Init();
    appLog("boot: mp3 tracks=%d mode=%d", mp3TrackCount(),
           g_app.prefs.mp3_mode);

    appEnterShelf();
    appLog("boot: ready books=%d cats=%d cat_view=%d", g_app.lib.count,
           g_app.cats.count, g_app.cat_view ? 1 : 0);

    /* Tell the user what the last reading position was, so it is obvious that
     * progress survived the previous exit (menu -> 继续上次阅读 jumps there). */
    char last_title[96];
    int last_pct = -1;
    if (appLastReadInfo(last_title, sizeof(last_title), &last_pct)) {
        appLog("progress: last read pct=%d title=%s", last_pct, last_title);
        if (last_pct >= 0)
            appShowToast("上次读到《%s》%d%%，START 菜单可「继续上次阅读」",
                         last_title, last_pct);
        else
            appShowToast("上次阅读：《%s》，START 菜单可「继续上次阅读」",
                         last_title);
    }
    return !g_app.quit;
}

void appUpdate(u32 down, u32 held, const touchPosition *touch)
{
    const uint64_t now = appNowMs();
    if (g_app.toast[0] && now > g_app.toast_until) g_app.toast[0] = 0;
    if (g_app.quit) return;
    /* v1.7: keep the MP3 stream/CSND queue running even while a blocking UI
     * operation (pagination, scan) owns the frame. */
    mp3Update();
    if (g_app.busy) return;
    if (g_app.screen == APP_SCREEN_SHELF) {
        uiShelfUpdate(down, held, touch);
    } else if (g_app.screen == APP_SCREEN_READER) {
        uiReaderUpdate(down, held, touch);
    } else if (g_app.screen == APP_SCREEN_WIFI) {
        wifiTransferUpdate(down, held, touch);
        if (wifiTransferWantsExit())
            appLeaveWifi();
    }
}

void appDraw(void)
{
    if (g_app.quit) return;
    if (g_app.busy) {
        appDrawBusy(NULL, -1);
        return;
    }
    if (g_app.screen == APP_SCREEN_SHELF) {
        rdSetRotation(0);
        rdFrameBegin();
        rdSceneTop(TH_BG_DEEP);
        uiShelfDrawTop();
        rdSceneBottom(TH_BG);
        uiShelfDrawBottom();
        rdFrameEnd();
    } else if (g_app.screen == APP_SCREEN_WIFI) {
        rdSetRotation(0);
        rdFrameBegin();
        rdSceneTop(TH_BG_DEEP);
        wifiTransferDrawTop();
        rdSceneBottom(TH_BG);
        wifiTransferDrawBottom();
        rdFrameEnd();
    } else {
        rdSetRotation(g_app.prefs.rotation);
        rdFrameBegin();
        rdSceneTop(TH_PAPER);
        uiReaderDrawTop();
        /* v1.7: the MP3 player panel is drawn in fixed physical 320x240
         * coordinates, so switch the bottom scene back to rotation 0. */
        if (appMp3PlayerVisible())
            rdSetRotation(0);
        rdSceneBottom(TH_BG);
        uiReaderDrawBottom();
        rdFrameEnd();
    }
    appFrameStats();
}

void appExit(void)
{
    appSaveProgress(true);
    appCloseBook();
    prefsSave(&g_app.prefs);
    /* v1.7 subsystems (all must tolerate never having been initialised) */
    mp3Stop();
    mp3Exit();
    wifiTransferExit();
    if (s_boot_art_ok) {
        bootIntroExit();
        s_boot_art_ok = false;
    }
    chibiExit();
    appLog("exit");
    textExit();
}
