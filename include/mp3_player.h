#pragma once
/*
 * mp3_player.h - SD card MP3 player for the v1.7 "MP3 sync reading" mode.
 *
 * Tracks are scanned from sdmc:/music (plus one nested sub-directory level),
 * sdmc:/mp3, sdmc:/3ds/Reader/music, sdmc:/books/传书 (the WiFi transfer
 * target, audio detected by extension) and the SD card root (*.mp3, extension
 * case insensitive, at most 64, sorted by file name).  The selected track is
 * decoded with dr_mp3 to mono PCM16 at 22050 Hz and streamed
 * through one CSND channel with a 128 KiB ping-pong buffer (2 x 64 KiB linear
 * memory), a short fade in/out, automatic next track and a decode-free
 * duration estimate for the progress bar.  This module owns its CSND session:
 * it calls csndInit()/csndExit() once in mp3Init()/mp3Exit() and does not rely
 * on any other audio module.
 *
 * Everything is best effort: no SD card, no MP3 files, a broken MP3, a missing
 * CSND service or an allocation failure all degrade to a safe, logged state
 * with a human readable player UI.  All calls happen on the main thread.
 *
 * Integration notes for the Lead (app.c):
 *  - call mp3Init() once in appInit() (after rdInit/textInit/romfsInit);
 *    a false return is not fatal: no tracks or no CSND, the UI explains it.
 *  - call mp3Update() once per frame in appUpdate() (even while the player is
 *    hidden) so that playback and automatic track advance keep running.
 *  - call mp3Rescan() after files were uploaded to sdmc:/music (WiFi transfer).
 *  - The bottom player is drawn in PHYSICAL 320x240 coordinates (rotation 0).
 *    Enter the bottom scene with rotation 0, e.g. in appDraw():
 *        rdSetRotation(g_app.prefs.rotation);
 *        rdFrameBegin();
 *        rdSceneTop(TH_PAPER);
 *        uiReaderDrawTop();
 *        audioOn ? rdSetRotation(0) : (void)0;   // before rdSceneBottom
 *        rdSceneBottom(TH_BG);
 *        if (audioOn) mp3DrawBottom(); else uiReaderDrawBottom();
 *        rdFrameEnd();
 *    (rdSetRotation() only takes effect at the next rdScene*() begin, so
 *     changing it between the two scenes is legal and keeps the top screen.)
 *  - pass the PHYSICAL touch coordinates (touch->px, touch->py), not
 *    rdTouchToLogical() output, to the touch API.  For the progress bar drag
 *    forward all three events: press -> mp3TouchDown(), move -> mp3TouchMove(),
 *    release -> mp3TouchUp() (only the release commits the seek).
 *
 * Module ownership: audio teammate.  Contract frozen (see docs/V17-PLAN.md 3.4).
 */
#include <3ds.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* CSND initialisation + track scan (sdmc:/music + one sub-directory level,
   sdmc:/mp3, sdmc:/3ds/Reader/music, sdmc:/books/传书 and the SD root).
   Returns false when audio is unavailable or no track was found, but never
   crashes; mp3StateToken() / the player UI report the reason.
   Calling it again after a failure retries the initialisation. appInit calls. */
bool mp3Init(void);
void mp3Exit(void);
void mp3Rescan(void);          /* rescan after the WiFi transfer; keeps playback */
int  mp3TrackCount(void);
bool mp3HasTracks(void);

/* Per frame: streaming decode + CSND scheduling + fade + end detection.
   Costs ~0 while idle or paused (light polling only). */
void mp3Update(void);
void mp3Stop(void);
void mp3TogglePlay(void);      /* play / pause / resume / retry after an error */
bool mp3Next(void);
bool mp3Prev(void);

int  mp3CurrentTrack(void);    /* -1 = none */
bool mp3IsPlaying(void);
const char *mp3TrackName(int index);   /* file name without the extension */

double mp3PositionSeconds(void);
double mp3DurationSeconds(void);

/* Bottom screen player (320x240, rotation 0): track name, progress bar, time,
   three buttons (previous / play-pause / next) and the v1.8 "列表" toggle in
   the header, the mode line "MP3 同步阅读 · 上屏继续阅读" and a footer hint.
   Light UI: flat rects + text only (v1.6 light theme: white card, TH_ACCENT
   progress, pastel buttons).  While a seek drag is active the progress
   bar/time show the drag preview (fill + time + thumb) instead of the live
   position.  While the playlist overlay is open the whole bottom screen shows
   the playlist instead (see mp3PlaylistOpen below). */
void mp3DrawBottom(void);

/* ---- progress bar drag seek (v1.7.1) -------------------------------------
   All coordinates are PHYSICAL bottom screen coordinates (0..319, 0..239),
   player drawn at rotation 0, exactly like mp3HandleTouch().

   Hit areas (physical px):
     progress bar: x 14..306, y 58..88 (visual bar: x 20..300, y 70..76)
     previous:     x 22..110, y 104..148
     play/pause:   x 116..204, y 104..148
     next:         x 210..298, y 104..148
   The percent is computed from the VISUAL bar geometry (20..300) so it matches
   what is drawn. */
/* Press: button -> execute and return true; progress bar -> start the seek
   drag preview and return true; anything else -> false. */
bool mp3TouchDown(int px, int py);
/* Move while dragging: update the preview only (audio is not restarted yet);
   returns true while a seek drag is active. */
bool mp3TouchMove(int px, int py);
/* Release: commit the seek (stop CSND, reposition, refill, restore
   playing/paused) and end the drag. No-op when no drag is active. */
void mp3TouchUp(int px, int py);
/* Programmatic seek, percent 0..100 (clamped). No-op unless a track is
   playing, paused or loading. Stops the CSND channel + csndExecCmds, closes the
   decoder, resets the resampler/double buffer, re-opens the MP3 at the target
   source frame and refills the first block; a paused stream stays paused. */
void mp3SeekPercent(int percent);

/* Legacy v1.7 API: buttons only (kept for compatibility). New integrations
   should forward press/move/release to mp3TouchDown/Move/Up so that the
   progress bar drag works; mp3HandleTouch() does not start a drag. */
bool mp3HandleTouch(int px, int py);

/* ---- v1.8 bottom-screen playlist (playlist track selection) --------------
   While the reader is in MP3 sync mode the player header has a compact "列表"
   toggle button at the top right (physical px: x 246..300, y 10..30, hit box
   x 242..304, y 7..33).  It opens a near-full-screen overlay listing every
   scanned track as "播放列表 (当前/总数)" with numbered, ellipsized names; the
   playing track is highlighted in accent ink, the selected row in the lavender
   tint.  The overlay is drawn in PHYSICAL 320x240 coordinates (rotation 0),
   exactly like the player; the top screen keeps rendering the novel and
   playback continues.

   Controls while the overlay is open:
     A / tap a row          play that track immediately, list stays open
     UP / DOWN              move the highlight one row (clamped, no wrap)
     LEFT / RIGHT           page by a screen (7 rows)
     touch swipe up/down    move the highlight one row per ~3/4 row pitch
     B / SELECT / 列表 tap  close the overlay and return to the player
   B closes the list; START is NOT consumed (the reader integration still
   opens the reading menu, which closes the overlay).

   Logs (ASCII, for the automated tests):
     "mp3: playlist open count=N"
     "mp3: playlist select i=K/name=..."   (K 1-based, name filtered)
     "mp3: playlist close" */
bool mp3PlaylistOpen(void);        /* false when no audio / no tracks       */
void mp3PlaylistClose(void);       /* no-op when closed                     */
bool mp3PlaylistVisible(void);
/* key-down bitmask (KEY_UP/DOWN/LEFT/RIGHT/A/B/SELECT); true when consumed. */
bool mp3PlaylistHandleKey(u32 key);
/* Feed every touch frame: px > 0 press/move (physical coords), px <= 0 release
   (libctru reports 0,0 then; same convention as mp3TouchUp).  Returns true
   while the overlay owns the event. */
bool mp3PlaylistHandleTouch(int px, int py);

/* ASCII token for logs/tests: "off", "empty", "error", or
   "idle:<name>" / "loading:<name>" / "playing:<name>" / "paused:<name>"
   (name filtered to [A-Za-z0-9_.+-], "none" when there is no track).
   Points to static storage. */
const char *mp3StateToken(void);

#ifdef __cplusplus
}
#endif
