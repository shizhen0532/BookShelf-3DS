/*
 * mp3_player.c - SD card MP3 playback for the v1.7 "MP3 sync reading" mode.
 *
 * Pipeline (adapted from the proven duo3ds music_sd.c implementation):
 *   sdmc:/music(+1 subdir)|/mp3|/3ds/Reader/music|/books/传书|SD root
 *   -> dr_mp3 (minimp3 based, public domain)
 *   -> mono PCM16 -> linear resample to 22050 Hz -> two linearAlloc CSND blocks
 *   (64 KiB each) fed as a ping-pong stream to one CSND channel.
 *
 * Why streaming: the first block (~1.49 s of audio) is decoded in a couple of
 * frames with a 20 ms per-frame budget, so playback starts almost immediately;
 * every following block is decoded while the hardware plays the previous one.
 * Memory stays at 128 KiB, 48 kHz stereo sources are downmixed + resampled
 * inside the decode loop and long tracks are never truncated.
 *
 * CSND details (verified in duo3ds against libctru + 3dbrew CSND shared memory):
 *   - command 0xE configures block0 address/size + block1 address + loop mode.
 *     In normal loop mode the hardware plays block0 once, then repeats block1,
 *     reading the block1 address and the size register before every block.
 *   - command 0x3 (CSND_SetBlock(ch, 1, phys, size)) updates that block1
 *     address + size; issuing it while block N plays makes block N+1 play the
 *     new buffer (the ping-pong feed).
 *   - command 0x1 (CSND_SetPlayState) with 0 pauses / 1 resumes and keeps the
 *     channel position, so pause/resume is native and gapless.
 *   - command 0x0 (CSND_SetPlayStateR) stops and resets the channel.
 *   - CSND_TIMER(22050) runs at 0x3FEC3FC/timer Hz (~22055.9 Hz); that real
 *     rate is used for all wall-clock slot scheduling.
 *
 * This module owns the CSND session: csndInit() in mp3Init(), csndExit() in
 * mp3Exit().  There is no dependency on the duo3ds audio_app reference counting
 * anymore.  Everything is best effort: no SD card, no files, a corrupt MP3, a
 * missing CSND service or an allocation failure all end in a logged, safe UI.
 * All calls happen on the main thread; no malloc happens per frame.
 */

#include <3ds.h>
#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"

#include "app.h"        /* appLog() */
#include "mp3_player.h"

/* ------------------------------------------------------------------------- */
/* Tunables                                                                  */
/* ------------------------------------------------------------------------- */

#define MP3_TARGET_RATE        22050u          /* Hz, mono PCM16 */
#define MP3_BLOCK_SAMPLES      32768u          /* 1.49 s per block @ 22050 Hz */
#define MP3_BLOCK_BYTES        (MP3_BLOCK_SAMPLES * 2u)   /* 64 KiB */
#define MP3_STREAM_BYTES       (2u * MP3_BLOCK_BYTES)     /* 128 KiB total */
#define MP3_CHUNK_FRAMES       2048u           /* decoder scratch frames */
#define MP3_DECODE_BUDGET_MS   20u             /* per frame while streaming */
#define MP3_LOAD_BUDGET_MS     20u             /* per frame while first block fills */
#define MP3_SCHED_DELAY_MS     150u            /* wait after a boundary before
                                                  reprogramming block1, so the
                                                  hardware has read the old
                                                  value for the current block */
#define MP3_END_MARGIN_SAMPLES 480u            /* ~22 ms: stop before the last
                                                  block is looped again */
#define MP3_VOLUME             0.85f
#define MP3_FADE_IN_MS         120u
#define MP3_FADE_OUT_MS        120u
#define MP3_VOLUME_SEND_MS     12u
#define MP3_VOLUME_SEND_DELTA  0.006f
#define MP3_STATUS_LOG_MS      5000u           /* progress log while playing */

#define MP3_CSND_TIMER_BASE    0x3FEC3FCu

#define MP3_MAX_TRACKS         64
#define MP3_PATH_MAX           200
#define MP3_NAME_MAX           96

/* v1.8 scan coverage: files imported from a PC/phone can end up in several
   places ("主机可见但阅读器里没有"): the WiFi transfer target /books/传书, the
   SD root, a music sub-folder, ...  The scan visits all of them, one nested
   directory level below /music only, so the old 3DS stays fast. */
#define MP3_DIR_MUSIC          "sdmc:/music"
#define MP3_DIR_APP_MUSIC      "sdmc:/3ds/Reader/music"
#define MP3_DIR_MP3            "sdmc:/mp3"
#define MP3_DIR_BOOK_UPLOAD    "sdmc:/books/传书"
#define MP3_DIR_SD_ROOT        "sdmc:/"
#define MP3_MUSIC_SUBDIR_DEPTH 1   /* /music: one nested sub-directory level */

/* ------------------------------------------------------------------------- */
/* Types and state                                                           */
/* ------------------------------------------------------------------------- */

typedef enum {
    MP3_STATE_IDLE = 0,  /* service ready, nothing playing      */
    MP3_STATE_LOADING,   /* decoding the first block            */
    MP3_STATE_PLAYING,
    MP3_STATE_PAUSED,
    MP3_STATE_ENDED,     /* transient: auto advance follows     */
    MP3_STATE_ERROR
} Mp3State;

typedef struct {
    char path[MP3_PATH_MAX];
    char name[MP3_NAME_MAX];
    const char *source;
} Mp3Track;

/* scanner */
static Mp3Track s_tracks[MP3_MAX_TRACKS];
static int s_trackCount;
static bool s_scanned;
static bool s_noSd;
static int s_scanDirs;
static int s_current = -1;
static char s_currentName[MP3_NAME_MAX];

/* v1.8 bottom-screen playlist overlay */
static bool s_playlistVisible;
static int s_playlistSel;              /* highlighted row (track index)       */
static int s_playlistScroll;           /* first visible row                   */
static bool s_playlistTouchDown;       /* stylus press in progress            */
static int s_playlistTouchPressX;      /* press x/y, used to detect a row tap */
static int s_playlistTouchPressY;
static int s_playlistTouchAnchorY;     /* swipe reference, moved one row/step */
static bool s_playlistSwiped;          /* the press scrolled instead of tap   */

/* audio service (CSND) */
static bool s_inited;
static bool s_csndReady;
static u32 s_channel;
static u32 s_csndTimer;
static double s_playRate;              /* real playback rate of the timer */
static bool s_channelOn;
static float s_gain;
static float s_fadeFrom;
static float s_fadeTo;
static u64 s_fadeStartMs;
static u32 s_fadeDurationMs;
static u64 s_lastVolumeSendMs;

/* public playback state */
static Mp3State s_state = MP3_STATE_IDLE;
static double s_durationSec;

/* stream buffers (2 * MP3_BLOCK_BYTES linear memory) */
static s16 *s_pcm;
static u32 s_pcmPhys;
static u32 s_bufSamples[2];
static bool s_ready[2];
static int s_fillBuf = -1;
static u32 s_fillSamples;
static u64 s_decodedSamples;

/* stream scheduling */
static bool s_started;                 /* ConfigureChannel was issued */
static bool s_oneshot;                 /* whole track fits in one block */
static bool s_eof;
static u64 s_totalSamples;
static int s_curSlot;
static int s_curBuf;
static u32 s_slotSamples;
static u64 s_slotStartMs;
static u64 s_slotStartSample;
static bool s_scheduledNext;
static bool s_paused;
static u64 s_pauseAtMs;
static double s_pausedPosSamples;
static bool s_pendingPause;

/* decoder */
static FILE *s_fp;
static drmp3 s_mp3;
static u64 s_fileDataStart;
static u64 s_fileDataEnd;
static u64 s_filePos;
static u32 s_srcChannels;
static u32 s_srcRate;
static double s_step;
static s16 s_decoded[MP3_CHUNK_FRAMES * 2];
static s16 s_mono[MP3_CHUNK_FRAMES + 1];
static s16 s_carry;
static bool s_firstChunk;
static double s_chunkBase;
static double s_resamplePos;
static int s_loadPercent;
static u64 s_lastStatusLogMs;
static bool s_loggedFirstBlock;        /* "mp3: decode first block ready" */
static bool s_decoderInited;           /* drmp3_init succeeded -> safe to uninit */

/* stream analysis (used by the seek positioning; filled in on every open) */
static u32 s_spf;                      /* samples per MPEG frame (1152/576) */
static double s_frameBytes;            /* average compressed bytes per MPEG frame */
static bool s_cbr;                     /* constant bitrate detected */
static bool s_tocValid;                /* Xing/Info TOC usable for seeking */
static u8 s_toc[100];                  /* Xing/Info TOC (position per percent) */
static u64 s_streamBytes;              /* dataEnd - dataStart */

/* seek / progress dragging */
static double s_positionBaseSec;       /* track time represented by stream sample 0 */
static bool s_seekStartPaused;         /* post-seek first block must stay paused */
static bool s_dragActive;              /* progress bar drag in progress */
static int s_dragPercent;              /* drag preview position 0..100 */

/* diagnostics strings */
static char s_stateTrack[48] = "none";
static char s_token[96] = "off";
static char s_error[64];

/* forward declarations */
static bool mp3PlayIndex(int index);
static void mp3FinishTrack(void);
static bool mp3SeekSeconds(double targetSec, int percent);
static void mp3PlaylistClampState(void);
static void drawPlaylistOverlay(void);

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static u64 mp3NowMs(void)
{
    return svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000);
}

static void mp3SetError(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(s_error, sizeof(s_error), fmt, args);
    va_end(args);
    appLog("mp3: error: %s", s_error);
}

/* ASCII filter for log tokens: [A-Za-z0-9_.+-] only, spaces become '_'.
   Chinese file names stay in the UI; the log only keeps the ASCII parts so
   automated tests can match plain ASCII. */
static void mp3FilterAsciiName(const char *name, char *out, size_t cap)
{
    size_t j = 0;
    if (out && cap > 0 && name) {
        for (const char *p = name; *p && j + 1 < cap; ++p) {
            unsigned char c = (unsigned char)*p;
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                c == '.' || c == '+') {
                out[j++] = (char)c;
            } else if (c == ' ') {
                if (j > 0 && out[j - 1] != '_')
                    out[j++] = '_';
            }
        }
    }
    if (!out || cap == 0)
        return;
    if (j == 0) {
        if (cap >= 5)
            memcpy(out, "none", 5);
        else
            out[0] = 0;
    } else {
        out[j] = 0;
    }
}

/* STATE value alphabet: [A-Za-z0-9_.+-] only, spaces become '_'. */
static void mp3SetStateTrack(const char *name)
{
    mp3FilterAsciiName(name, s_stateTrack, sizeof(s_stateTrack));
}

/* Name shown in the player UI: the streamed track, or the selection. */
static const char *mp3DisplayName(void)
{
    if (s_currentName[0])
        return s_currentName;
    if (s_current >= 0 && s_current < s_trackCount)
        return s_tracks[s_current].name;
    return "";
}

static float mp3FadeGain(u64 now)
{
    if (s_fadeDurationMs == 0)
        return s_fadeTo;
    if (now <= s_fadeStartMs)
        return s_fadeFrom;
    u64 elapsed = now - s_fadeStartMs;
    if (elapsed >= (u64)s_fadeDurationMs)
        return s_fadeTo;
    float t = (float)elapsed / (float)s_fadeDurationMs;
    return s_fadeFrom + (s_fadeTo - s_fadeFrom) * t;
}

static void mp3FadeSet(float target, u32 durationMs)
{
    u64 now = mp3NowMs();
    s_fadeFrom = mp3FadeGain(now);
    s_fadeTo = target;
    s_fadeStartMs = now;
    s_fadeDurationMs = durationMs ? durationMs : 1u;
}

/* ------------------------------------------------------------------------- */
/* Scanner                                                                   */
/* ------------------------------------------------------------------------- */

static bool mp3HasMp3Extension(const char *name)
{
    size_t len = strlen(name);
    if (len < 5)
        return false;
    const char *ext = name + len - 4;
    return ext[0] == '.' &&
           (ext[1] == 'm' || ext[1] == 'M') &&
           (ext[2] == 'p' || ext[2] == 'P') &&
           (ext[3] == '3');
}

static int mp3CompareTracks(const void *a, const void *b)
{
    const char *na = ((const Mp3Track *)a)->name;
    const char *nb = ((const Mp3Track *)b)->name;
    for (;; ++na, ++nb) {
        unsigned char ca = (unsigned char)*na, cb = (unsigned char)*nb;
        if (ca >= 'A' && ca <= 'Z')
            ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb)
            return (int)ca - (int)cb;
        if (!ca)
            return 0;
    }
}

static void mp3TrackNameFromFile(const char *fileName, char *out, size_t cap)
{
    size_t len = strlen(fileName);
    if (len > 4)
        len -= 4; /* strip ".mp3" */
    if (len >= cap)
        len = cap - 1;
    /* never cut a UTF-8 sequence in half (Chinese file names) */
    while (len > 0 && ((unsigned char)fileName[len] & 0xC0) == 0x80)
        --len;
    memcpy(out, fileName, len);
    out[len] = 0;
}

/* Joins a directory and an entry name with exactly one separator.  The SD root
   is "sdmc:/", so a naive "%s/%s" would produce "sdmc://name" and fail. */
static bool mp3JoinPath(char *out, size_t cap, const char *dir, const char *name)
{
    const size_t dirLen = strlen(dir);
    const bool hasSep = dirLen > 0 &&
                        (dir[dirLen - 1] == '/' || dir[dirLen - 1] == ':');
    const int n = hasSep ? snprintf(out, cap, "%s%s", dir, name)
                         : snprintf(out, cap, "%s/%s", dir, name);
    return n > 0 && (size_t)n < cap;
}

/* Appends one already validated *.mp3 file to the track list. */
static void mp3AddTrack(const char *path, const char *fileName,
                        const char *sourceLabel)
{
    Mp3Track *track = &s_tracks[s_trackCount];
    snprintf(track->path, sizeof(track->path), "%s", path);
    mp3TrackNameFromFile(fileName, track->name, sizeof(track->name));
    track->source = sourceLabel;
    ++s_trackCount;
}

/* Scans one directory for *.mp3 files (extension already case insensitive, so
   Photos/01-GAME.MP3 works too).  subdirDepth > 0 also descends into nested
   directories: /music gets one level (album folders) but never deeper, so a
   deeply nested SD card cannot make the scan slow.  Every directory opened
   successfully counts in s_scanDirs (the dirs=N log field). */
static void mp3ScanDirRec(const char *dir, const char *sourceLabel,
                          int subdirDepth)
{
    DIR *handle = opendir(dir);
    if (!handle)
        return;
    ++s_scanDirs;

    struct dirent *entry;
    while ((entry = readdir(handle)) != NULL) {
        if (s_trackCount >= MP3_MAX_TRACKS)
            break;
        if (entry->d_name[0] == '.')
            continue;

        char path[MP3_PATH_MAX];
        if (!mp3JoinPath(path, sizeof(path), dir, entry->d_name))
            continue;

        const bool isMp3 = mp3HasMp3Extension(entry->d_name);
        struct stat st;
        bool statOk = false;
        if (subdirDepth > 0 || isMp3)
            statOk = (stat(path, &st) == 0);

        if (statOk && S_ISDIR(st.st_mode)) {
            if (subdirDepth > 0)
                mp3ScanDirRec(path, sourceLabel, subdirDepth - 1);
            continue;
        }
        if (!isMp3)
            continue;
        if (statOk && !S_ISREG(st.st_mode))
            continue;

        mp3AddTrack(path, entry->d_name, sourceLabel);
    }
    closedir(handle);
}

/* Scans every MP3 location known for v1.8.  Order only matters for the 64
   track cap; the final list is sorted by file name, like before. */
static void mp3ScanAll(void)
{
    s_trackCount = 0;
    s_scanDirs = 0;
    s_scanned = true;
    mp3ScanDirRec(MP3_DIR_MUSIC, "music", MP3_MUSIC_SUBDIR_DEPTH);
    mp3ScanDirRec(MP3_DIR_MP3, "mp3", 0);
    mp3ScanDirRec(MP3_DIR_APP_MUSIC, "3ds/Reader/music", 0);
    mp3ScanDirRec(MP3_DIR_BOOK_UPLOAD, "books/传书", 0);
    mp3ScanDirRec(MP3_DIR_SD_ROOT, "sd", 0);
    s_noSd = (s_scanDirs == 0);

    if (s_trackCount > 1)
        qsort(s_tracks, (size_t)s_trackCount, sizeof(Mp3Track), mp3CompareTracks);

    if (s_current >= s_trackCount)
        s_current = -1;
}

/* Rebuilds the track list while keeping the current playback running: the
   active stream is matched by path so a WiFi upload does not stop the music. */
void mp3Rescan(void)
{
    char keep[MP3_PATH_MAX];
    bool hadSelection = (s_current >= 0 && s_current < s_trackCount);
    keep[0] = 0;
    if (hadSelection)
        snprintf(keep, sizeof(keep), "%s", s_tracks[s_current].path);

    mp3ScanAll();

    if (hadSelection) {
        int found = -1;
        for (int i = 0; i < s_trackCount; ++i) {
            if (strcmp(s_tracks[i].path, keep) == 0) {
                found = i;
                break;
            }
        }
        if (found >= 0) {
            s_current = found;
        } else {
            /* The playing file vanished from the list: keep streaming it (the
               FILE handle stays valid) but the next/prev buttons start over. */
            s_current = -1;
            if (s_started)
                appLog("mp3: rescan removed the playing file, stream keeps running");
        }
    } else if (s_current >= s_trackCount) {
        s_current = -1;
        s_currentName[0] = 0;
    }

    if (s_playlistVisible && s_trackCount <= 0)
        mp3PlaylistClose();

    /* v1.8: machine readable coverage line (Lead's automated assertions grep
       "mp3: scan dirs=" and "mp3: scan tracks=").  dirs counts every directory
       opened successfully, found is the candidate count before the cap/sort. */
    appLog("mp3: scan dirs=%d found=%d", s_scanDirs, s_trackCount);
    appLog("mp3: scan tracks=%d dirs=%d no_sd=%d", s_trackCount, s_scanDirs,
           s_noSd ? 1 : 0);
}

/* ------------------------------------------------------------------------- */
/* CSND helpers                                                              */
/* ------------------------------------------------------------------------- */

static bool mp3CsndInit(void)
{
    if (s_csndReady)
        return true;

    Result rc = csndInit();
    if (R_FAILED(rc)) {
        mp3SetError("CSND init failed 0x%08lX", (unsigned long)rc);
        return false;
    }

    u32 mask = csndChannels;
    if (!mask) {
        mp3SetError("No CSND channel available");
        csndExit();
        return false;
    }

    /* This module is the only CSND user in the app: take the lowest channel. */
    u32 channel = 0;
    for (int i = 0; i < 32; ++i) {
        if (mask & (1u << i)) {
            channel = (u32)i;
            break;
        }
    }
    s_channel = channel;
    s_csndTimer = CSND_TIMER(MP3_TARGET_RATE);
    s_playRate = (double)MP3_CSND_TIMER_BASE / (double)s_csndTimer;
    s_csndReady = true;
    appLog("mp3: csnd ready mask=0x%08lX ch=%u timer=%u rate=%.2f",
           (unsigned long)mask, (unsigned)s_channel, (unsigned)s_csndTimer,
           s_playRate);
    return true;
}

static bool mp3EnsureStreamMem(void)
{
    if (s_pcm)
        return true;

    s_pcm = (s16 *)linearAlloc(MP3_STREAM_BYTES);
    if (!s_pcm) {
        mp3SetError("Out of linear memory for audio");
        appLog("mp3: linearAlloc(%u) failed", (unsigned)MP3_STREAM_BYTES);
        return false;
    }
    s_pcmPhys = osConvertVirtToPhys(s_pcm);
    if (s_pcmPhys == 0) {
        linearFree(s_pcm);
        s_pcm = NULL;
        mp3SetError("Audio buffer is not physical memory");
        return false;
    }
    appLog("mp3: stream buffers %u bytes (2x%u) phys=0x%08lX",
           (unsigned)MP3_STREAM_BYTES, (unsigned)MP3_BLOCK_BYTES,
           (unsigned long)s_pcmPhys);
    return true;
}

static void mp3FreeStreamMem(void)
{
    /* Only ever called after mp3StopChannelNow() (or from mp3Exit after it):
       the hardware must not read the blocks while we free them. NULL-safe and
       idempotent: a second call is a no-op. */
    if (!s_pcm)
        return;
    appLog("mp3: stream mem free phys=0x%08lX bytes=%u",
           (unsigned long)s_pcmPhys, (unsigned)MP3_STREAM_BYTES);
    linearFree(s_pcm);
    s_pcm = NULL;
    s_pcmPhys = 0;
    s_ready[0] = s_ready[1] = false;
    s_bufSamples[0] = s_bufSamples[1] = 0;
    s_fillBuf = -1;
    s_fillSamples = 0;
}

static void mp3ApplyVolume(u64 now, bool force)
{
    if (!s_csndReady || !s_channelOn)
        return;
    float current = mp3FadeGain(now);
    if (current < 0.0f)
        current = 0.0f;
    else if (current > 1.0f)
        current = 1.0f;
    if (force || (now - s_lastVolumeSendMs >= (u64)MP3_VOLUME_SEND_MS &&
                  fabsf(current - s_gain) >= MP3_VOLUME_SEND_DELTA)) {
        CSND_SetVol(s_channel, CSND_VOL(current, 0.0f), 0);
        csndExecCmds(true);
        s_gain = current;
        s_lastVolumeSendMs = now;
    }
}

static bool mp3ConfigureChannel(int loopMode, u32 firstBytes)
{
    if (!s_csndReady || !s_pcm)
        return false;

    u32 timer = s_csndTimer;
    if (timer < 0x0042)
        timer = 0x0042;
    else if (timer > 0xFFFF)
        timer = 0xFFFF;

    u32 flags = SOUND_FORMAT_16BIT | SOUND_LOOPMODE((u32)loopMode) |
                SOUND_LINEAR_INTERP;
    flags &= ~0xFFFF001Fu;
    flags |= SOUND_ENABLE | SOUND_CHANNEL(s_channel) | (timer << 16);

    u32 volumes = CSND_VOL(0.0f, 0.0f);
    CSND_SetChnRegs(flags, s_pcmPhys, s_pcmPhys + MP3_BLOCK_BYTES, firstBytes,
                    volumes, 0);
    Result rc = csndExecCmds(true);
    if (R_FAILED(rc)) {
        mp3SetError("CSND configure failed");
        return false;
    }
    s_channelOn = true;
    return true;
}

static void mp3ProgramNextBlock(int buf, u32 samples)
{
    if (!s_csndReady || !s_channelOn)
        return;
    CSND_SetBlock((int)s_channel, 1,
                  s_pcmPhys + (u32)buf * MP3_BLOCK_BYTES, samples * 2u);
    csndExecCmds(true);
    s_scheduledNext = true;
}

static void mp3StopChannelNow(void)
{
    /* Stop the hardware first and wait for the CSND command queue to drain:
       only after this may the caller close the decoder or free the stream
       buffers (otherwise the DMA engine could still read them). */
    if (s_channelOn) {
        CSND_SetPlayStateR(s_channel, 0);
        csndExecCmds(true);
        s_channelOn = false;
        appLog("mp3: csnd stop ch=%u", (unsigned)s_channel);
    }
    s_gain = 0.0f;
    s_fadeFrom = 0.0f;
    s_fadeTo = 0.0f;
    s_fadeDurationMs = 0;
    s_pendingPause = false;
    s_paused = false;
}

/* ------------------------------------------------------------------------- */
/* Decoder                                                                   */
/* ------------------------------------------------------------------------- */

static void mp3CloseDecoder(void)
{
    /* Idempotent: the drmp3 object is only uninitialised when init succeeded,
       and the FILE is only closed once. Order: decoder -> file. */
    if (s_decoderInited) {
        drmp3_uninit(&s_mp3);
        s_decoderInited = false;
    }
    if (s_fp) {
        fclose(s_fp);
        s_fp = NULL;
    }
}

static size_t mp3ReadProc(void *userData, void *bufferOut, size_t bytesToRead)
{
    FILE *fp = (FILE *)userData;
    if (!fp || bytesToRead == 0)
        return 0;
    u64 available = (s_fileDataEnd > s_filePos) ? (s_fileDataEnd - s_filePos) : 0;
    if ((u64)bytesToRead > available)
        bytesToRead = (size_t)available;
    if (bytesToRead == 0)
        return 0;
    size_t got = fread(bufferOut, 1, bytesToRead, fp);
    s_filePos += got;
    return got;
}

/* ---- MPEG frame header parsing (header-only, no decoding) --------------- */

typedef struct {
    bool mpeg1;
    u32  bitrate;       /* bits/s */
    u32  sampleRate;    /* Hz */
    u32  spf;           /* PCM samples per MPEG frame (1152 / 576) */
    double frameBytes;  /* average compressed bytes per frame */
    int  channelMode;   /* 3 = mono, 0/1/2 = stereo variants */
} Mp3FrameHeader;

static bool mp3ParseFrameHeader(const u8 *p, size_t avail, Mp3FrameHeader *out)
{
    static const u16 mpeg1Bitrate[16] = {0, 32, 40, 48, 56, 64, 80, 96,
                                         112, 128, 160, 192, 224, 256, 320, 0};
    static const u16 mpeg2Bitrate[16] = {0, 8, 16, 24, 32, 40, 48, 56,
                                         64, 80, 96, 112, 128, 144, 160, 0};
    static const u32 mpeg1Rate[3] = {44100, 48000, 32000};
    static const u32 mpeg2Rate[3] = {22050, 24000, 16000};
    static const u32 mpeg25Rate[3] = {11025, 12000, 8000};

    if (!p || avail < 4 || !out)
        return false;
    if (p[0] != 0xFF || (p[1] & 0xE0) != 0xE0)
        return false;

    const u8 b1 = p[1], b2 = p[2], b3 = p[3];
    const int version = (b1 >> 3) & 3;   /* 3=MPEG1 2=MPEG2 0=MPEG2.5 */
    const int layer = (b1 >> 1) & 3;     /* 1 = Layer III */
    const int bitrateIdx = (b2 >> 4) & 0xF;
    const int sampleRateIdx = (b2 >> 2) & 3;
    const int channelMode = (b3 >> 6) & 3;
    if (version == 1 || layer != 1 || bitrateIdx == 0 || bitrateIdx == 0xF ||
        sampleRateIdx == 3)
        return false;

    const bool mpeg1 = (version == 3);
    const u32 sampleRate = mpeg1 ? mpeg1Rate[sampleRateIdx]
                           : (version == 2 ? mpeg2Rate[sampleRateIdx]
                                           : mpeg25Rate[sampleRateIdx]);
    const u32 bitrate =
        (mpeg1 ? mpeg1Bitrate[bitrateIdx] : mpeg2Bitrate[bitrateIdx]) * 1000u;
    if (!sampleRate || !bitrate)
        return false;

    out->mpeg1 = mpeg1;
    out->bitrate = bitrate;
    out->sampleRate = sampleRate;
    out->spf = mpeg1 ? 1152u : 576u;
    /* Layer III frame size: MPEG1 144*bitrate/rate, MPEG2/2.5 72*bitrate/rate */
    out->frameBytes = (mpeg1 ? 144.0 : 72.0) * (double)bitrate /
                      (double)sampleRate;
    out->channelMode = channelMode;
    return true;
}

/* Scans a small window at an absolute file offset for one valid frame header. */
static bool mp3ScanFrameAt(FILE *fp, u64 pos, Mp3FrameHeader *out)
{
    if (!fp || pos >= s_fileDataEnd)
        return false;
    if (fseek(fp, (long)pos, SEEK_SET) != 0)
        return false;
    u8 buf[2048];
    size_t got = fread(buf, 1, sizeof(buf), fp);
    for (size_t i = 0; i + 4 <= got; ++i) {
        if (buf[i] == 0xFF && (buf[i + 1] & 0xE0) == 0xE0 &&
            mp3ParseFrameHeader(buf + i, got - i, out))
            return true;
    }
    return false;
}

/* Fast, decode-free stream analysis from the first MPEG frame header:
 *  - duration (exact with a Xing/Info frame count, else size/bitrate estimate),
 *  - samples/frame and average frame size (CBR seek math),
 *  - CBR flag (Info tag, or matching bitrates sampled deeper in the stream),
 *  - Xing/Info TOC (percent -> byte position) for approximate VBR seeking.
 * Used by the UI and by the progress bar seek; never decodes audio. */
static void mp3AnalyzeStream(FILE *fp)
{
    s_durationSec = 0.0;
    s_spf = 0;
    s_frameBytes = 0.0;
    s_cbr = false;
    s_tocValid = false;
    s_streamBytes = s_fileDataEnd > s_fileDataStart
                        ? s_fileDataEnd - s_fileDataStart
                        : 0;
    if (s_streamBytes < 128 || fseek(fp, (long)s_fileDataStart, SEEK_SET) != 0)
        return;

    u8 buf[4096];
    size_t got = fread(buf, 1, sizeof(buf), fp);
    if (got < 4)
        return;

    size_t i = 0;
    Mp3FrameHeader fh;
    for (; i + 4 <= got; ++i) {
        if (buf[i] == 0xFF && (buf[i + 1] & 0xE0) == 0xE0 &&
            mp3ParseFrameHeader(buf + i, got - i, &fh))
            break;
    }
    if (i + 4 > got)
        return;

    s_spf = fh.spf;
    s_frameBytes = fh.frameBytes;

    /* Xing/Info tag: sits after the first frame header + side info. */
    const size_t sideInfo = fh.mpeg1 ? (fh.channelMode == 3 ? 17u : 32u)
                                     : (fh.channelMode == 3 ? 9u : 17u);
    const size_t xingOfs = i + 4 + sideInfo;
    bool tagInfo = false;
    bool tagXing = false;
    if (xingOfs + 8 <= got) {
        if (!memcmp(buf + xingOfs, "Xing", 4))
            tagXing = true;
        else if (!memcmp(buf + xingOfs, "Info", 4))
            tagInfo = true;
    }
    if (tagXing || tagInfo) {
        const u8 *x = buf + xingOfs + 4;
        const u32 flags = ((u32)x[0] << 24) | ((u32)x[1] << 16) |
                          ((u32)x[2] << 8) | (u32)x[3];
        size_t p = xingOfs + 8;
        u32 frames = 0;
        if (flags & 1u) {
            if (p + 4 <= got) {
                frames = ((u32)buf[p] << 24) | ((u32)buf[p + 1] << 16) |
                         ((u32)buf[p + 2] << 8) | (u32)buf[p + 3];
                p += 4;
            }
        }
        if (flags & 2u)
            p += 4;                 /* stream byte count (unused) */
        if (flags & 4u) {           /* TOC: 100 bytes, 0..255 per percent */
            if (p + 100 <= got) {
                memcpy(s_toc, buf + p, sizeof(s_toc));
                s_tocValid = true;
                p += 100;
            }
        }
        if (flags & 8u)
            p += 4;                 /* quality */
        if (frames > 0 && frames < 2000000u)
            s_durationSec = (double)frames * (double)fh.spf /
                            (double)fh.sampleRate;
        /* "Info" marks CBR streams, "Xing" marks VBR streams. */
        s_cbr = tagInfo;
    }

    if (!tagXing && !tagInfo) {
        /* No Xing/Info tag: sample two far apart frames to detect CBR. */
        Mp3FrameHeader a, b;
        const u64 p1 = s_fileDataStart + s_streamBytes * 3u / 10u;
        const u64 p2 = s_fileDataStart + s_streamBytes * 7u / 10u;
        if (mp3ScanFrameAt(fp, p1, &a) && mp3ScanFrameAt(fp, p2, &b) &&
            a.bitrate == fh.bitrate && b.bitrate == fh.bitrate &&
            a.sampleRate == fh.sampleRate && b.sampleRate == fh.sampleRate)
            s_cbr = true;
    }

    if (s_durationSec <= 0.0)
        s_durationSec = (double)s_streamBytes * 8.0 / (double)fh.bitrate;

    if (fseek(fp, (long)s_fileDataStart, SEEK_SET) != 0)
        appLog("mp3: warning: cannot rewind after analysis");
}

static bool mp3OpenTrack(int index)
{
    const char *path = s_tracks[index].path;
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        mp3SetError("Cannot open MP3");
        appLog("mp3: fopen failed: %s", path);
        return false;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        mp3SetError("Cannot seek the MP3");
        return false;
    }
    long fileSizeLong = ftell(fp);
    if (fileSizeLong <= 0) {
        fclose(fp);
        mp3SetError("Empty MP3 file");
        return false;
    }
    u64 fileSize = (u64)fileSizeLong;

    /* Skip ID3v2 (10 byte header + syncsafe size). */
    u64 dataStart = 0;
    u8 header[10];
    if (fseek(fp, 0, SEEK_SET) == 0 &&
        fread(header, 1, sizeof(header), fp) == sizeof(header) &&
        header[0] == 'I' && header[1] == 'D' && header[2] == '3') {
        u32 tagSize = ((u32)(header[6] & 0x7F) << 21) |
                      ((u32)(header[7] & 0x7F) << 14) |
                      ((u32)(header[8] & 0x7F) << 7) |
                      (u32)(header[9] & 0x7F);
        dataStart = 10u + (u64)tagSize;
        if (dataStart + 16u >= fileSize)
            dataStart = 0; /* broken size field: let the decoder resync */
    }

    /* Drop the ID3v1 trailer. */
    u64 dataEnd = fileSize;
    if (fileSize > 128u && fseek(fp, (long)(fileSize - 128u), SEEK_SET) == 0) {
        u8 tag[3];
        if (fread(tag, 1, sizeof(tag), fp) == sizeof(tag) &&
            tag[0] == 'T' && tag[1] == 'A' && tag[2] == 'G')
            dataEnd = fileSize - 128u;
    }
    if (dataEnd <= dataStart + 16u) {
        fclose(fp);
        mp3SetError("No MP3 audio data");
        return false;
    }

    s_fp = fp;
    s_fileDataStart = dataStart;
    s_fileDataEnd = dataEnd;
    s_filePos = dataStart;
    s_firstChunk = true;
    s_chunkBase = 0.0;
    s_resamplePos = 0.0;
    s_carry = 0;

    mp3AnalyzeStream(fp);
    if (fseek(fp, (long)dataStart, SEEK_SET) != 0) {
        fclose(fp);
        s_fp = NULL;
        mp3SetError("Cannot seek the MP3");
        return false;
    }
    s_filePos = dataStart;

    if (!drmp3_init(&s_mp3, mp3ReadProc, NULL, NULL, NULL, fp, NULL)) {
        mp3SetError("Not a decodable MP3");
        appLog("mp3: drmp3_init failed: %s", path);
        fclose(fp);
        s_fp = NULL;
        return false;
    }
    s_decoderInited = true;

    s_srcChannels = s_mp3.channels;
    s_srcRate = s_mp3.sampleRate;
    if (s_srcChannels < 1 || s_srcChannels > 2 ||
        s_srcRate < 8000 || s_srcRate > 48000) {
        mp3SetError("Unsupported MP3 format");
        appLog("mp3: unsupported format ch=%u rate=%u",
               (unsigned)s_srcChannels, (unsigned)s_srcRate);
        mp3CloseDecoder();
        return false;
    }
    s_step = (double)s_srcRate / (double)MP3_TARGET_RATE;

    appLog("mp3: open i=%d src=%uHz ch=%u data=%u bytes est=%.1fs cbr=%d toc=%d",
           index + 1, (unsigned)s_srcRate, (unsigned)s_srcChannels,
           (unsigned)(dataEnd - dataStart), s_durationSec, s_cbr ? 1 : 0,
           s_tocValid ? 1 : 0);
    return true;
}

/* Re-opens the current track at an arbitrary byte position of the audio stream
   (used by the progress bar seek: the decoder resyncs to the next MPEG frame).
   File bounds and the duration estimate from mp3OpenTrack() are kept. */
static bool mp3OpenAtByte(int index, u64 bytePos)
{
    if (index < 0 || index >= s_trackCount)
        return false;
    const char *path = s_tracks[index].path;
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        mp3SetError("Cannot open MP3 for seek");
        return false;
    }

    if (bytePos < s_fileDataStart)
        bytePos = s_fileDataStart;
    if (s_fileDataEnd > 16u && bytePos > s_fileDataEnd - 16u)
        bytePos = s_fileDataEnd - 16u;

    if (fseek(fp, (long)bytePos, SEEK_SET) != 0) {
        fclose(fp);
        mp3SetError("Cannot seek the MP3 file");
        return false;
    }

    s_fp = fp;
    s_filePos = bytePos;
    s_firstChunk = true;
    s_chunkBase = 0.0;
    s_resamplePos = 0.0;
    s_carry = 0;

    if (!drmp3_init(&s_mp3, mp3ReadProc, NULL, NULL, NULL, fp, NULL)) {
        mp3SetError("Seek position is not decodable");
        appLog("mp3: seek reopen FAILED byte=%llu",
               (unsigned long long)bytePos);
        fclose(fp);
        s_fp = NULL;
        return false;
    }
    s_decoderInited = true;

    s_srcChannels = s_mp3.channels;
    s_srcRate = s_mp3.sampleRate;
    if (s_srcChannels < 1 || s_srcChannels > 2 ||
        s_srcRate < 8000 || s_srcRate > 48000) {
        mp3SetError("Seek produced an unsupported stream");
        mp3CloseDecoder();
        return false;
    }
    s_step = (double)s_srcRate / (double)MP3_TARGET_RATE;

    appLog("mp3: seek reopen byte=%llu src=%uHz ch=%u",
           (unsigned long long)bytePos, (unsigned)s_srcRate,
           (unsigned)s_srcChannels);
    return true;
}

static void mp3Downmix(u32 frames)
{
    if (!s_firstChunk)
        s_mono[0] = s_carry;

    if (s_srcChannels >= 2) {
        for (u32 i = 0; i < frames; ++i) {
            s32 left = s_decoded[i * 2u];
            s32 right = s_decoded[i * 2u + 1u];
            s_mono[1u + i] = (s16)((left + right) / 2);
        }
    } else {
        for (u32 i = 0; i < frames; ++i)
            s_mono[1u + i] = s_decoded[i];
    }

    if (s_firstChunk) {
        s_mono[0] = s_mono[1];
        s_chunkBase = -1.0;
        s_firstChunk = false;
    }
    s_carry = s_mono[frames];
}

/* Resamples the current chunk into the block currently being filled. */
static void mp3Resample(u32 frames)
{
    if (s_fillBuf < 0 || s_fillSamples >= MP3_BLOCK_SAMPLES)
        return;

    s16 *dst = s_pcm + (u32)s_fillBuf * MP3_BLOCK_SAMPLES;
    double chunkEnd = s_chunkBase + (double)frames;
    while (s_resamplePos + 1.0 <= chunkEnd) {
        double position = s_resamplePos - s_chunkBase;
        int i0 = (int)position;
        if (i0 < 0)
            i0 = 0;
        else if ((u32)i0 > frames - 1u)
            i0 = (int)(frames - 1u);
        double frac = position - (double)i0;
        if (frac < 0.0)
            frac = 0.0;
        else if (frac > 1.0)
            frac = 1.0;
        s32 a = s_mono[i0];
        s32 b = s_mono[i0 + 1];
        s32 mixed = a + (s32)((double)(b - a) * frac);
        if (mixed > 32767)
            mixed = 32767;
        else if (mixed < -32768)
            mixed = -32768;
        dst[s_fillSamples++] = (s16)mixed;
        ++s_decodedSamples;
        if (s_fillSamples >= MP3_BLOCK_SAMPLES)
            return;
        s_resamplePos += s_step;
    }
    s_chunkBase = chunkEnd;
}

/* Flushes the completed fill buffer to physical memory and marks it ready. */
static void mp3FinishFill(void)
{
    if (s_fillBuf < 0)
        return;
    int buf = s_fillBuf;
    s_bufSamples[buf] = s_fillSamples;
    if (s_fillSamples > 0)
        CSND_FlushDataCache(s_pcm + (u32)buf * MP3_BLOCK_SAMPLES,
                            s_fillSamples * 2u);
    s_ready[buf] = s_fillSamples > 0;
    s_fillBuf = -1;
    s_fillSamples = 0;

    if (s_eof) {
        s_totalSamples = s_decodedSamples;
        if (s_playRate > 1.0)
            s_durationSec = s_positionBaseSec +
                            (double)s_totalSamples / s_playRate;
        appLog("mp3: decoded all %u samples dur=%.2fs (base=%.2fs)",
               (unsigned)s_decodedSamples, s_durationSec, s_positionBaseSec);
    }
}

/* Decodes into the current fill buffer until it is full, EOF, or the deadline. */
static bool mp3DecodeStep(u64 deadlineMs)
{
    bool finished = false;

    while (!s_eof && s_fillBuf >= 0) {
        if (s_fillSamples >= MP3_BLOCK_SAMPLES) {
            mp3FinishFill();
            finished = true;
            break;
        }
        if (mp3NowMs() >= deadlineMs)
            break;
        drmp3_uint64 got = drmp3_read_pcm_frames_s16(&s_mp3, MP3_CHUNK_FRAMES,
                                                     s_decoded);
        if (got == 0) {
            s_eof = true;
            s_totalSamples = s_decodedSamples;
            mp3FinishFill();
            finished = true;
            break;
        }
        u32 frames = (u32)got;
        mp3Downmix(frames);
        mp3Resample(frames);
        if (s_fillSamples >= MP3_BLOCK_SAMPLES) {
            mp3FinishFill();
            finished = true;
            break;
        }
    }
    return finished;
}

/* ------------------------------------------------------------------------- */
/* Stream scheduling                                                         */
/* ------------------------------------------------------------------------- */

static double mp3PositionSamplesNow(void)
{
    if (s_state == MP3_STATE_PAUSED ||
        (s_state == MP3_STATE_PLAYING && s_paused))
        return s_pausedPosSamples;
    if (s_state != MP3_STATE_PLAYING)
        return 0.0;

    u64 now = mp3NowMs();
    double elapsed = now >= s_slotStartMs ? (double)(now - s_slotStartMs) : 0.0;
    double inSlot = elapsed * s_playRate / 1000.0;
    if (inSlot < 0.0)
        inSlot = 0.0;
    if (inSlot > (double)s_slotSamples)
        inSlot = (double)s_slotSamples;
    double position = (double)s_slotStartSample + inSlot;
    if (s_eof && position > (double)s_totalSamples)
        position = (double)s_totalSamples;
    return position;
}

static u32 mp3SlotDurationMs(u32 samples)
{
    if (s_playRate < 1.0 || samples == 0)
        return 1;
    return (u32)((double)samples * 1000.0 / s_playRate);
}

/* Starts CSND playback of the decoded first block. */
static void mp3StartPlayback(void)
{
    if (!s_ready[0] || s_bufSamples[0] == 0) {
        s_state = MP3_STATE_ERROR;
        mp3SetError("No audio decoded");
        return;
    }

    s_curSlot = 0;
    s_curBuf = 0;
    s_slotSamples = s_bufSamples[0];
    s_slotStartSample = 0;
    s_slotStartMs = mp3NowMs();
    s_scheduledNext = false;

    bool one = s_eof && s_totalSamples <= (u64)s_bufSamples[0];
    s_oneshot = one;

    if (one) {
        if (!mp3ConfigureChannel(CSND_LOOPMODE_ONESHOT, s_bufSamples[0] * 2u)) {
            s_state = MP3_STATE_ERROR;
            return;
        }
        s_fillBuf = -1;
    } else {
        if (!mp3ConfigureChannel(CSND_LOOPMODE_NORMAL, s_slotSamples * 2u)) {
            s_state = MP3_STATE_ERROR;
            return;
        }
        s_fillBuf = 1;
        s_fillSamples = 0;
        s_ready[1] = false;
        s_bufSamples[1] = 0;
    }

    s_started = true;
    s_state = MP3_STATE_PLAYING;
    s_gain = 0.0f;
    s_fadeFrom = 0.0f;
    s_fadeTo = MP3_VOLUME;
    s_fadeStartMs = mp3NowMs();
    s_fadeDurationMs = MP3_FADE_IN_MS;
    s_lastVolumeSendMs = 0;
    s_loadPercent = 100;
    s_lastStatusLogMs = 0;
    appLog("mp3: state=playing i=%d/%d name=%s block0=%u samples oneshot=%d pos=%.2fs",
           s_current + 1, s_trackCount, s_stateTrack, s_bufSamples[0],
           one ? 1 : 0, mp3PositionSeconds());

    /* A seek that started while paused must not make a sound: the channel was
       configured (and started) by CSND_SetChnRegs, so pause it right away;
       the native CSND pause keeps the position for the next resume. */
    if (s_seekStartPaused) {
        s_seekStartPaused = false;
        CSND_SetPlayState(s_channel, 0);
        csndExecCmds(true);
        s_paused = true;
        s_pausedPosSamples = 0.0;
        s_pauseAtMs = mp3NowMs();
        s_slotStartMs = s_pauseAtMs;
        s_pendingPause = false;
        s_state = MP3_STATE_PAUSED;
        s_gain = 0.0f;
        s_fadeFrom = 0.0f;
        s_fadeTo = 0.0f;
        s_fadeDurationMs = 1;
        appLog("mp3: state=paused at %.2fs (seek)", mp3PositionSeconds());
    }
}

static void mp3FinishTrack(void)
{
    double position = mp3PositionSeconds();
    appLog("mp3: finish begin i=%d/%d pos=%.2fs", s_current + 1, s_trackCount,
           position);
    mp3StopChannelNow();     /* stop + csndExecCmds before closing the decoder */
    mp3CloseDecoder();
    s_started = false;
    s_state = MP3_STATE_ENDED;
    s_dragActive = false;    /* a new track invalidates a pending drag preview */
    appLog("mp3: state=ended i=%d/%d name=%s pos=%.2fs", s_current + 1,
           s_trackCount, s_stateTrack, position);

    if (s_trackCount > 0) {
        int next = (s_current >= 0 && s_current < s_trackCount)
                       ? (s_current + 1) % s_trackCount
                       : 0;
        appLog("mp3: auto next -> %d/%d", next + 1, s_trackCount);
        mp3PlayIndex(next);
    }
}

/* Advances block boundaries using the CSND timer wall clock and feeds the next
   block into the hardware. */
static void mp3StreamTick(u64 now)
{
    if (!s_started || s_paused)
        return;

    if (s_oneshot) {
        if (s_eof) {
            double position = mp3PositionSamplesNow();
            if (position >= (double)s_totalSamples -
                            (double)MP3_END_MARGIN_SAMPLES) {
                mp3FinishTrack();
            }
        }
        return;
    }

    for (;;) {
        u32 slotMs = mp3SlotDurationMs(s_slotSamples);
        if (now < s_slotStartMs + (u64)slotMs)
            break;

        u64 boundaryMs = s_slotStartMs + (u64)slotMs;
        u64 nextStartSample = s_slotStartSample + (u64)s_slotSamples;

        if (s_eof && nextStartSample >= s_totalSamples) {
            mp3FinishTrack();
            return;
        }

        int nextSlot = s_curSlot + 1;
        int nextBuf = nextSlot & 1;
        if (!s_ready[nextBuf]) {
            /* Decode did not keep up (rare: decode runs ~7-30x realtime).
               Pause at the boundary, buffer a block, restart from it. */
            appLog("mp3: buffer underrun at slot %d", nextSlot);
            CSND_SetPlayState(s_channel, 0);
            csndExecCmds(true);
            u64 deadline = mp3NowMs() + 60;
            while (!s_ready[nextBuf] && !s_eof && s_fillBuf >= 0)
                mp3DecodeStep(deadline);
            if (!s_ready[nextBuf]) {
                s_state = MP3_STATE_ERROR;
                mp3SetError("Audio decode underrun");
                mp3StopChannelNow();
                return;
            }
            if (!mp3ConfigureChannel(CSND_LOOPMODE_NORMAL,
                                     s_bufSamples[nextBuf] * 2u)) {
                s_state = MP3_STATE_ERROR;
                return;
            }
            s_curSlot = nextSlot;
            s_curBuf = nextBuf;
            s_slotSamples = s_bufSamples[nextBuf];
            s_slotStartSample = nextStartSample;
            s_slotStartMs = mp3NowMs();
            s_fillBuf = (nextSlot + 1) & 1;
            s_fillSamples = 0;
            s_ready[s_fillBuf] = false;
            s_scheduledNext = false;
            s_fadeFrom = 0.0f;
            s_fadeTo = MP3_VOLUME;
            s_fadeStartMs = s_slotStartMs;
            s_fadeDurationMs = MP3_FADE_IN_MS;
            return;
        }

        s_curSlot = nextSlot;
        s_curBuf = nextBuf;
        s_slotSamples = s_bufSamples[nextBuf];
        s_slotStartSample = nextStartSample;
        s_slotStartMs = boundaryMs;
        s_fillBuf = (s_curSlot + 1) & 1;
        s_fillSamples = 0;
        s_ready[s_fillBuf] = false;
        s_bufSamples[s_fillBuf] = 0;
        s_scheduledNext = false;
    }

    /* Program block1 for the next boundary once the fill buffer is ready and
       the hardware has already read the previous block1 values. */
    int nextBuf = (s_curSlot + 1) & 1;
    if (!s_scheduledNext && s_fillBuf < 0 && s_ready[nextBuf] &&
        s_bufSamples[nextBuf] > 0 &&
        now >= s_slotStartMs + (u64)MP3_SCHED_DELAY_MS) {
        mp3ProgramNextBlock(nextBuf, s_bufSamples[nextBuf]);
    }
}

/* ------------------------------------------------------------------------- */
/* Public playback core                                                      */
/* ------------------------------------------------------------------------- */

static void mp3ResetStreamState(void)
{
    s_bufSamples[0] = s_bufSamples[1] = 0;
    s_ready[0] = s_ready[1] = false;
    s_fillBuf = -1;
    s_fillSamples = 0;
    s_decodedSamples = 0;
    s_started = false;
    s_oneshot = false;
    s_eof = false;
    s_totalSamples = 0;
    s_curSlot = 0;
    s_curBuf = 0;
    s_slotSamples = 0;
    s_slotStartMs = 0;
    s_slotStartSample = 0;
    s_scheduledNext = false;
    s_paused = false;
    s_pauseAtMs = 0;
    s_pausedPosSamples = 0.0;
    s_pendingPause = false;
    s_loadPercent = 0;
    s_loggedFirstBlock = false;
    s_positionBaseSec = 0.0;
    s_seekStartPaused = false;
    s_dragActive = false;
}

static bool mp3PlayIndex(int index)
{
    if (index < 0 || index >= s_trackCount) {
        mp3SetError("No such track");
        return false;
    }
    if (!s_csndReady) {
        s_state = MP3_STATE_ERROR;
        mp3SetError("Audio unavailable");
        return false;
    }
    if (!mp3EnsureStreamMem()) {
        s_state = MP3_STATE_ERROR;
        return false;
    }

    mp3StopChannelNow();
    mp3CloseDecoder();
    mp3ResetStreamState();
    s_error[0] = 0;
    s_current = index;
    snprintf(s_currentName, sizeof(s_currentName), "%s", s_tracks[index].name);
    mp3SetStateTrack(s_tracks[index].name);
    s_state = MP3_STATE_LOADING;
    s_durationSec = 0.0;
    s_lastStatusLogMs = 0;

    if (!mp3OpenTrack(index)) {
        s_state = MP3_STATE_ERROR;
        return false;
    }
    s_fillBuf = 0;
    s_fillSamples = 0;
    s_ready[0] = false;
    appLog("mp3: play i=%d/%d name=%s src=%s", index + 1, s_trackCount,
           s_tracks[index].name, s_tracks[index].source);
    appLog("mp3: state=loading");
    return true;
}

static void mp3PauseInternal(void)
{
    if (s_state == MP3_STATE_LOADING) {
        mp3StopChannelNow();
        mp3CloseDecoder();
        s_seekStartPaused = false;
        s_state = MP3_STATE_IDLE;
        appLog("mp3: state=idle (cancelled while loading)");
        return;
    }
    if (s_state != MP3_STATE_PLAYING || s_paused)
        return;
    s_pausedPosSamples = mp3PositionSamplesNow();
    s_paused = true; /* freeze boundary processing immediately */
    s_pendingPause = true;
    mp3FadeSet(0.0f, MP3_FADE_OUT_MS);
    appLog("mp3: pause requested at %.2fs", mp3PositionSeconds());
}

static void mp3ResumeInternal(void)
{
    if (s_state != MP3_STATE_PAUSED)
        return;
    u64 now = mp3NowMs();
    if (s_channelOn) {
        CSND_SetPlayState(s_channel, 1);
        csndExecCmds(true);
        s_slotStartMs += now - s_pauseAtMs;
        s_paused = false;
        s_state = MP3_STATE_PLAYING;
        s_fadeFrom = 0.0f;
        s_fadeTo = MP3_VOLUME;
        s_fadeStartMs = now;
        s_fadeDurationMs = MP3_FADE_IN_MS;
        appLog("mp3: state=playing (resume at %.2fs)", mp3PositionSeconds());
        return;
    }
    /* Channel was lost: restart from the beginning (rare). */
    s_state = MP3_STATE_PLAYING;
    s_paused = false;
    mp3PlayIndex(s_current);
}

/* ------------------------------------------------------------------------- */
/* Public API (contract, see include/mp3_player.h)                           */
/* ------------------------------------------------------------------------- */

bool mp3Init(void)
{
    s_inited = true;
    if (!s_scanned) {
        mp3ScanAll();
        appLog("mp3: scan dirs=%d found=%d", s_scanDirs, s_trackCount);
    }
    if (!s_csndReady)
        mp3CsndInit();

    appLog("mp3: init csnd=%d ch=%u tracks=%d dirs=%d no_sd=%d",
           s_csndReady ? 1 : 0, (unsigned)s_channel, s_trackCount, s_scanDirs,
           s_noSd ? 1 : 0);
    if (s_trackCount == 0)
        appLog("mp3: state=empty (no .mp3 in /music(+1 subdir), /mp3, "
               "/3ds/Reader/music, /books/传书, SD root)");
    return s_csndReady && s_trackCount > 0;
}

void mp3Exit(void)
{
    /* Idempotent teardown, in hardware-safe order:
       1) stop the CSND channel and drain the command queue (no DMA left),
       2) close the decoder FILE,
       3) free the linear stream buffers,
       4) reset the state machine, 5) release CSND. Safe to call twice. */
    appLog("mp3: exit begin inited=%d csnd=%d fp=%d pcm=%d state=%d",
           s_inited ? 1 : 0, s_csndReady ? 1 : 0, s_fp ? 1 : 0,
           s_pcm ? 1 : 0, (int)s_state);
    mp3StopChannelNow();
    appLog("mp3: exit channel stopped");
    mp3CloseDecoder();
    appLog("mp3: exit decoder closed");
    mp3FreeStreamMem();
    mp3ResetStreamState();
    s_state = MP3_STATE_IDLE;
    s_current = -1;
    s_currentName[0] = 0;
    s_durationSec = 0.0;
    s_dragActive = false;
    s_playlistVisible = false;
    s_playlistSel = 0;
    s_playlistScroll = 0;
    s_playlistTouchDown = false;
    s_playlistSwiped = false;
    s_error[0] = 0;
    mp3SetStateTrack(NULL);
    s_trackCount = 0;
    s_scanned = false;
    s_scanDirs = 0;
    if (s_csndReady) {
        csndExit();
        s_csndReady = false;
        appLog("mp3: csnd released");
    }
    s_inited = false;
    appLog("mp3: exit done");
}

int mp3TrackCount(void)
{
    return s_trackCount;
}

bool mp3HasTracks(void)
{
    return s_trackCount > 0;
}

const char *mp3TrackName(int index)
{
    if (index < 0 || index >= s_trackCount)
        return "";
    return s_tracks[index].name;
}

int mp3CurrentTrack(void)
{
    return s_current;
}

bool mp3IsPlaying(void)
{
    return s_state == MP3_STATE_PLAYING && !s_paused;
}

double mp3PositionSeconds(void)
{
    double samples = mp3PositionSamplesNow();
    if (s_playRate < 1.0)
        return s_positionBaseSec;
    return s_positionBaseSec + samples / s_playRate;
}

double mp3DurationSeconds(void)
{
    return s_durationSec;
}

void mp3Stop(void)
{
    const int wasState = (int)s_state;
    const bool wasActive = (s_state == MP3_STATE_PLAYING ||
                            s_state == MP3_STATE_PAUSED ||
                            s_state == MP3_STATE_LOADING ||
                            s_state == MP3_STATE_ENDED);
    appLog("mp3: stop begin state=%d ch_on=%d fp=%d", wasState,
           s_channelOn ? 1 : 0, s_fp ? 1 : 0);
    /* hardware first, then the decoder FILE: same order as mp3Exit */
    mp3StopChannelNow();
    mp3CloseDecoder();
    s_started = false;
    s_paused = false;
    s_pendingPause = false;
    s_seekStartPaused = false;
    s_dragActive = false;
    s_positionBaseSec = 0.0;
    if (s_state != MP3_STATE_ERROR)
        s_state = MP3_STATE_IDLE;
    appLog("mp3: stop done state=%d was_active=%d", (int)s_state,
           wasActive ? 1 : 0);
    if (wasActive)
        appLog("mp3: state=idle (stopped)");
}

void mp3TogglePlay(void)
{
    if (s_state == MP3_STATE_PLAYING && !s_paused) {
        mp3PauseInternal();
        return;
    }
    if (s_state == MP3_STATE_PAUSED) {
        mp3ResumeInternal();
        return;
    }
    if (s_state == MP3_STATE_LOADING) {
        mp3PauseInternal(); /* cancels the load */
        return;
    }
    if (s_trackCount <= 0)
        return;
    if (!s_csndReady && !mp3CsndInit()) {
        s_state = MP3_STATE_ERROR;
        return;
    }
    s_error[0] = 0;
    int index = (s_current >= 0 && s_current < s_trackCount) ? s_current : 0;
    mp3PlayIndex(index);
}

bool mp3Next(void)
{
    if (s_trackCount == 0)
        return false;
    if (!s_csndReady && !mp3CsndInit()) {
        s_state = MP3_STATE_ERROR;
        return false;
    }
    int next = (s_current < 0) ? 0 : (s_current + 1) % s_trackCount;
    return mp3PlayIndex(next);
}

bool mp3Prev(void)
{
    if (s_trackCount == 0)
        return false;
    if (!s_csndReady && !mp3CsndInit()) {
        s_state = MP3_STATE_ERROR;
        return false;
    }
    int prev = (s_current < 0) ? 0 : (s_current + s_trackCount - 1) % s_trackCount;
    return mp3PlayIndex(prev);
}

static int mp3LoadPercentNow(void)
{
    if (s_state == MP3_STATE_LOADING) {
        int percent = (int)((u64)s_fillSamples * 100u / (u64)MP3_BLOCK_SAMPLES);
        if (percent > 99)
            percent = 99;
        if (percent < s_loadPercent)
            percent = s_loadPercent;
        s_loadPercent = percent;
        return percent;
    }
    if (s_state == MP3_STATE_PLAYING || s_state == MP3_STATE_PAUSED ||
        s_state == MP3_STATE_ENDED)
        return 100;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Progress bar seek                                                         */
/* ------------------------------------------------------------------------- */

/* Byte offset in the audio stream for a requested track time:
 *  - CBR: exact frame math (Layer III frame size is constant; padding averages
 *    out over the track, so the error stays below one MPEG frame);
 *  - VBR with a Xing/Info TOC: interpolated percent -> byte position
 *    (TOC resolution is 1/256 of the stream: typically well under a second);
 *  - otherwise: linear time/byte ratio estimate.
 * The decoder is re-opened at this offset and resyncs to the next MPEG frame. */
static u64 mp3ByteForTime(double targetSec)
{
    const double dur = s_durationSec;
    if (dur <= 0.01 || s_streamBytes == 0)
        return s_fileDataStart;
    if (targetSec < 0.0)
        targetSec = 0.0;
    else if (targetSec > dur)
        targetSec = dur;

    double byteOff = 0.0;
    if (s_cbr && s_spf > 0 && s_frameBytes > 0.0) {
        const double srcFrames = targetSec * (double)s_srcRate;
        const double mpegFrames = srcFrames / (double)s_spf;
        byteOff = mpegFrames * s_frameBytes;
    } else if (s_tocValid) {
        const double pct = targetSec / dur * 100.0;
        int i0 = (int)pct;
        if (i0 < 0)
            i0 = 0;
        else if (i0 > 99)
            i0 = 99;
        const double frac = pct - (double)i0;
        const double v0 = (double)s_toc[i0];
        const double v1 = (i0 + 1 < 100) ? (double)s_toc[i0 + 1] : 256.0;
        byteOff = (v0 + (v1 - v0) * frac) / 256.0 * (double)s_streamBytes;
    } else {
        byteOff = targetSec / dur * (double)s_streamBytes;
    }
    if (byteOff < 0.0)
        byteOff = 0.0;
    if (byteOff > (double)s_streamBytes)
        byteOff = (double)s_streamBytes;

    u64 pos = s_fileDataStart + (u64)byteOff;
    /* keep at least one MPEG frame + sync room for the decoder to init from */
    if (s_fileDataEnd > 1024u && pos > s_fileDataEnd - 1024u)
        pos = s_fileDataEnd - 1024u;
    return pos;
}

/* Restarts the current track at targetSec: stop the hardware, close the
 * decoder, reset the resampler + double buffer, re-open at the target frame and
 * refill block0. The previous playing/paused state is restored when the new
 * first block is ready (s_seekStartPaused). */
static bool mp3SeekSeconds(double targetSec, int percent)
{
    const bool wasActive = (s_state == MP3_STATE_PLAYING ||
                            s_state == MP3_STATE_PAUSED ||
                            s_state == MP3_STATE_LOADING);
    if (!wasActive || !s_fp || s_current < 0 || s_current >= s_trackCount)
        return false;
    if (s_durationSec <= 0.01)
        return false;

    const bool wasPaused = (s_state == MP3_STATE_PAUSED) ||
                           (s_state == MP3_STATE_PLAYING && s_paused);
    if (targetSec < 0.0)
        targetSec = 0.0;
    if (targetSec > s_durationSec - 0.10)
        targetSec = s_durationSec - 0.10;
    if (targetSec < 0.0)
        targetSec = 0.0;

    const u64 bytePos = mp3ByteForTime(targetSec);
    appLog("mp3: seek -> %d%% t=%.2fs byte=%llu cbr=%d toc=%d was_paused=%d",
           percent, targetSec, (unsigned long long)bytePos, s_cbr ? 1 : 0,
           s_tocValid ? 1 : 0, wasPaused ? 1 : 0);

    /* 1) stop the CSND channel and drain the command queue: the hardware must
          not read the old blocks/decoder memory while we tear them down */
    mp3StopChannelNow();
    s_started = false;
    /* 2) close the decoder FILE and reset the resampler + double buffer */
    mp3CloseDecoder();
    mp3ResetStreamState();
    s_error[0] = 0;
    s_state = MP3_STATE_LOADING;
    /* 3) re-open the file at the target frame and refill block0 from there */
    if (!mp3OpenAtByte(s_current, bytePos)) {
        mp3SetError("Seek failed");
        s_state = MP3_STATE_ERROR;
        return false;
    }
    s_positionBaseSec = targetSec;
    s_seekStartPaused = wasPaused;
    s_fillBuf = 0;
    s_fillSamples = 0;
    s_ready[0] = false;
    appLog("mp3: seek loading base=%.2fs resume=%s", targetSec,
           wasPaused ? "paused" : "playing");
    return true;
}

void mp3SeekPercent(int percent)
{
    if (percent < 0)
        percent = 0;
    else if (percent > 100)
        percent = 100;
    if (!s_inited || !s_csndReady || s_trackCount <= 0)
        return;
    if (s_state != MP3_STATE_PLAYING && s_state != MP3_STATE_PAUSED &&
        s_state != MP3_STATE_LOADING) {
        appLog("mp3: seek ignored state=%d", (int)s_state);
        return;
    }
    if (s_durationSec <= 0.01) {
        appLog("mp3: seek ignored (unknown duration)");
        return;
    }
    mp3SeekSeconds(s_durationSec * (double)percent / 100.0, percent);
}

void mp3Update(void)
{
    u64 now = mp3NowMs();

    switch (s_state) {
    case MP3_STATE_LOADING: {
        if (!s_fp) {
            s_state = MP3_STATE_ERROR;
            mp3SetError("MP3 file closed unexpectedly");
            break;
        }
        if (s_fillBuf < 0) {
            s_fillBuf = 0;
            s_fillSamples = 0;
            s_ready[0] = false;
        }
        bool finished = mp3DecodeStep(now + (u64)MP3_LOAD_BUDGET_MS);
        if (!s_loggedFirstBlock && finished) {
            s_loggedFirstBlock = true;
            appLog("mp3: decode first block ready (%u samples)",
                   (unsigned)s_bufSamples[0]);
        }
        if (s_ready[0] || s_eof) {
            if (s_bufSamples[0] > 0) {
                mp3StartPlayback();
            } else {
                s_state = MP3_STATE_ERROR;
                mp3SetError("Decoded audio too short");
            }
        }
        break;
    }
    case MP3_STATE_PLAYING: {
        if (s_pendingPause) {
            mp3ApplyVolume(now, false);
            bool fadeDone = s_fadeDurationMs == 0 ||
                            now - s_fadeStartMs >= (u64)s_fadeDurationMs;
            if (fadeDone) {
                /* Native CSND pause keeps the channel position. */
                CSND_SetPlayState(s_channel, 0);
                csndExecCmds(true);
                s_pauseAtMs = mp3NowMs();
                s_pendingPause = false;
                s_state = MP3_STATE_PAUSED;
                appLog("mp3: state=paused at %.2fs", mp3PositionSeconds());
            }
            break;
        }

        mp3StreamTick(now);
        if (s_state != MP3_STATE_PLAYING)
            break;

        if (s_fillBuf >= 0)
            mp3DecodeStep(now + (u64)MP3_DECODE_BUDGET_MS);

        mp3ApplyVolume(now, false);

        if (now - s_lastStatusLogMs >= (u64)MP3_STATUS_LOG_MS) {
            u8 active = 0;
            bool haveActive = R_SUCCEEDED(csndIsPlaying(s_channel, &active));
            appLog("mp3: pos=%.2f/%.2f csnd_active=%d ch=%u",
                   mp3PositionSeconds(), s_durationSec,
                   haveActive ? (int)active : -1, (unsigned)s_channel);
            s_lastStatusLogMs = now;
        }
        break;
    }
    case MP3_STATE_PAUSED:
    default:
        break;
    }
}

const char *mp3StateToken(void)
{
    const char *kind;
    if (!s_inited) {
        kind = "off";
    } else if (!s_csndReady) {
        kind = "error";
    } else if (s_trackCount <= 0) {
        kind = "empty";
    } else {
        switch (s_state) {
        case MP3_STATE_LOADING:
        case MP3_STATE_ENDED:
            kind = "loading";
            break;
        case MP3_STATE_PLAYING:
            kind = s_paused ? "paused" : "playing";
            break;
        case MP3_STATE_PAUSED:
            kind = "paused";
            break;
        case MP3_STATE_ERROR:
            kind = "error";
            break;
        default:
            kind = "idle";
            break;
        }
    }
    if (!strcmp(kind, "off") || !strcmp(kind, "empty") ||
        !strcmp(kind, "error"))
        return kind;
    snprintf(s_token, sizeof(s_token), "%s:%s", kind, s_stateTrack);
    return s_token;
}

/* ------------------------------------------------------------------------- */
/* Bottom screen player UI (320x240, rotation 0)                             */
/* ------------------------------------------------------------------------- */

#define UI_W            320.0f
#define UI_H            240.0f
#define CARD_X          10.0f
#define CARD_Y          8.0f
#define CARD_W          300.0f
#define CARD_H          194.0f
#define CARD_PAD        10.0f
#define NAME_Y          (CARD_Y + 30.0f)
#define PROG_Y          (CARD_Y + 62.0f)
#define PROG_H          6.0f
#define TIME_Y          (CARD_Y + 72.0f)
#define BTN_Y           (CARD_Y + 96.0f)
#define BTN_W           88.0f
#define BTN_H           44.0f
#define BTN1_X          22.0f
#define BTN2_X          116.0f
#define BTN3_X          210.0f
#define MODE_Y          (CARD_Y + 152.0f)
#define ERRLINE_Y       (CARD_Y + 172.0f)
#define FOOTER_Y        210.0f

/* v1.8 playlist: the "列表" toggle button sits in the player header (top right,
   left of the track counter) and the playlist overlay is a near-full-screen
   card.  All values are PHYSICAL bottom-screen pixels (rotation 0), exactly
   like the rest of the player. */
#define LIST_BTN_X      (CARD_X + CARD_W - CARD_PAD - 54.0f)   /* 246 */
#define LIST_BTN_Y      (CARD_Y + 2.0f)                        /* 10  */
#define LIST_BTN_W      54.0f
#define LIST_BTN_H      20.0f
#define LIST_HIT_X0     (LIST_BTN_X - 4.0f)
#define LIST_HIT_X1     (LIST_BTN_X + LIST_BTN_W + 4.0f)
#define LIST_HIT_Y0     (LIST_BTN_Y - 3.0f)
#define LIST_HIT_Y1     (LIST_BTN_Y + LIST_BTN_H + 3.0f)

#define PL_X            6.0f
#define PL_Y            4.0f
#define PL_W            (UI_W - 12.0f)                         /* 308 */
#define PL_H            (UI_H - 8.0f)                          /* 232 */
#define PL_HEAD_H       30.0f
#define PL_LIST_Y       (PL_Y + PL_HEAD_H + 4.0f)              /* 38  */
#define PL_ROW_H        22.0f
#define PL_ROWS         7
#define PL_LIST_H       (PL_ROW_H * (float)PL_ROWS)            /* 154 */
#define PL_NAME_X       (PL_X + 40.0f)
#define PL_NAME_W       (PL_W - 40.0f - 20.0f)
#define PL_SCROLLBAR_X  (PL_X + PL_W - 8.0f)
#define PL_HINT_Y       (PL_Y + PL_H - 20.0f)

/* Progress bar touch area (physical bottom screen, rotation 0).
   Visual bar: x = CARD_X+CARD_PAD .. CARD_X+CARD_W-CARD_PAD, y = PROG_Y..+PROG_H
   (20..300 x, 70..76 y). The hit box is padded for the stylus/finger:
   x 14..306, y 58..88. Touch conversion uses the VISUAL bar geometry so the
   reported percent matches the drawn position. */
#define PROG_HIT_X0     (CARD_X + CARD_PAD - 6.0f)
#define PROG_HIT_X1     (CARD_X + CARD_W - CARD_PAD + 6.0f)
#define PROG_HIT_Y0     (PROG_Y - 12.0f)
#define PROG_HIT_Y1     (PROG_Y + PROG_H + 12.0f)

static void mp3FormatTime(double seconds, char *out, size_t cap)
{
    if (seconds < 0.0)
        seconds = 0.0;
    if (seconds > 359999.0)
        seconds = 359999.0;
    int total = (int)(seconds + 0.5);
    int minutes = total / 60;
    int secs = total % 60;
    snprintf(out, cap, "%d:%02d", minutes, secs);
}

/* Truncates a UTF-8 string on a codepoint boundary and appends an ellipsis
   when "…" is in the font atlas (falls back to "..."). */
static void mp3DrawTextEllipsized(const char *text, float x, float y,
                                  float maxWidth, uint32_t color)
{
    if (!text || !text[0])
        return;
    if (textWidth(text) <= maxWidth) {
        textDraw(text, x, y, color);
        return;
    }
    const char *suffix = textHasGlyph(0x2026) ? "\xE2\x80\xA6" : "...";
    const float suffixW = textWidth(suffix);
    char buf[MP3_NAME_MAX + 8];
    size_t len = strlen(text);
    if (len >= sizeof(buf))
        len = sizeof(buf) - 1 - strlen(suffix);
    while (len > 0) {
        memcpy(buf, text, len);
        buf[len] = 0;
        if (textWidth(buf) + suffixW <= maxWidth)
            break;
        --len;
        /* never split a UTF-8 continuation sequence */
        while (len > 0 && ((unsigned char)buf[len] & 0xC0) == 0x80)
            --len;
    }
    memcpy(buf + len, suffix, strlen(suffix) + 1);
    textDraw(buf, x, y, color);
}

static void drawCardFrame(void)
{
    /* white card + 1px border + highlight/shadow lines: the v1.6 card look */
    rdRect(CARD_X, CARD_Y, CARD_W, CARD_H, TH_CARD_LINE);
    rdRect(CARD_X + 1.0f, CARD_Y + 1.0f, CARD_W - 2.0f, CARD_H - 2.0f, TH_CARD);
    rdHLine(CARD_X + 2.0f, CARD_Y + 1.0f, CARD_W - 4.0f,
            C2D_Color32(255, 255, 255, 150));
    rdHLine(CARD_X + 2.0f, CARD_Y + CARD_H - 2.0f, CARD_W - 4.0f,
            TH_CARD_SHADOW);
    rdHLine(CARD_X + CARD_PAD, CARD_Y + 24.0f, CARD_W - 2.0f * CARD_PAD,
            TH_CARD_LINE);
}

static void drawProgressBar(float pct, bool loading, bool dragging)
{
    const float x = CARD_X + CARD_PAD;
    const float w = CARD_W - 2.0f * CARD_PAD;
    if (pct < 0.0f)
        pct = 0.0f;
    else if (pct > 1.0f)
        pct = 1.0f;

    rdRect(x, PROG_Y, w, PROG_H, TH_CARD_SHADOW);
    const uint32_t fill = (loading && !dragging) ? TH_ACCENT_DIM : TH_ACCENT;
    if (pct > 0.0f)
        rdRect(x, PROG_Y, w * pct, PROG_H, fill);

    /* Thumb: a thin marker while playing, a bigger knurled knob while the user
       drags the progress bar (seek preview: fill + time + thumb). */
    if (dragging) {
        const float kw = 10.0f;
        const float kh = 14.0f;
        float kx = x + w * pct - kw * 0.5f;
        const float ky = PROG_Y + PROG_H * 0.5f - kh * 0.5f;
        if (kx < x)
            kx = x;
        else if (kx > x + w - kw)
            kx = x + w - kw;
        rdRect(kx, ky, kw, kh, TH_ACCENT);
        rdRect(kx + 2.0f, ky + 2.0f, kw - 4.0f, kh - 4.0f, TH_CARD);
    } else if (pct > 0.0f) {
        float knob = x + w * pct - 2.0f;
        if (knob < x)
            knob = x;
        rdRect(knob, PROG_Y - 1.0f, 3.0f, PROG_H + 2.0f, TH_ACCENT);
    }
}

/* Touch x -> percent using the visual bar geometry (20..300 px). */
static int mp3PercentFromPx(int px)
{
    const float x = CARD_X + CARD_PAD;
    const float w = CARD_W - 2.0f * CARD_PAD;
    float t = ((float)px - x) / w;
    if (t < 0.0f)
        t = 0.0f;
    else if (t > 1.0f)
        t = 1.0f;
    return (int)(t * 100.0f + 0.5f);
}

static bool uiProgressHit(int px, int py)
{
    return (float)px >= PROG_HIT_X0 && (float)px <= PROG_HIT_X1 &&
           (float)py >= PROG_HIT_Y0 && (float)py <= PROG_HIT_Y1;
}

/* Seek is only meaningful while a track is loaded (playing/paused/loading). */
static bool mp3CanSeekNow(void)
{
    if (!s_inited || !s_csndReady || s_trackCount <= 0 || !s_fp)
        return false;
    if (s_durationSec <= 0.01)
        return false;
    return s_state == MP3_STATE_PLAYING || s_state == MP3_STATE_PAUSED ||
           s_state == MP3_STATE_LOADING;
}

static void drawButton(float x, const char *label, bool primary, bool enabled)
{
    uint32_t border, body, ink;
    if (!enabled) {
        border = TH_CARD_LINE;
        body = TH_BG;
        ink = TH_MUTED;
    } else if (primary) {
        border = TH_ACCENT;
        body = TH_ACCENT;
        ink = TH_WHITE;
    } else {
        border = TH_ACCENT_DIM;
        body = TH_TINT;
        ink = TH_ACCENT;
    }

    rdRect(x, BTN_Y, BTN_W, BTN_H, border);
    rdRect(x + 1.0f, BTN_Y + 1.0f, BTN_W - 2.0f, BTN_H - 2.0f, body);
    if (enabled && primary) {
        rdHLine(x + 2.0f, BTN_Y + 2.0f, BTN_W - 4.0f,
                C2D_Color32(255, 255, 255, 70));
        rdHLine(x + 2.0f, BTN_Y + BTN_H - 2.0f, BTN_W - 4.0f,
                C2D_Color32(74, 92, 168, 255));
    } else if (enabled) {
        rdHLine(x + 2.0f, BTN_Y + 2.0f, BTN_W - 4.0f, TH_WHITE);
        rdHLine(x + 2.0f, BTN_Y + BTN_H - 2.0f, BTN_W - 4.0f, TH_CARD_SHADOW);
    }
    textSetSize(16);
    textDrawCenter(label, x + BTN_W * 0.5f, BTN_Y + (BTN_H - 16.0f) * 0.5f,
                   ink);
}

static void drawFooter(void)
{
    rdRect(0.0f, FOOTER_Y, UI_W, UI_H - FOOTER_Y,
           C2D_Color32(240, 234, 223, 240));
    rdHLine(0.0f, FOOTER_Y, UI_W, TH_CARD_LINE);
    textSetSize(12);
    textDrawFit("触摸按钮播放/暂停 · 拖动进度条调节", 10.0f, FOOTER_Y + 1.0f,
                UI_W - 20.0f, TH_INK_DIM);
    textDrawFit("列表 / SELECT 选歌 · 关闭 MP3 同步恢复双屏连读", 10.0f,
                FOOTER_Y + 15.0f, UI_W - 20.0f, TH_INK_DIM);
}

static void drawHeader(const char *right)
{
    textSetSize(12);
    textDraw("MP3 播放器", CARD_X + CARD_PAD, CARD_Y + 6.0f, TH_ACCENT);
    if (right && right[0])
        textDrawRight(right, LIST_BTN_X - 8.0f, CARD_Y + 6.0f, TH_MUTED);
}

/* v1.8: compact "列表" toggle in the player header (20 px tall, deliberately
   smaller than the 44 px transport buttons so the old hit areas/tests do not
   move).  While the playlist is open the same button is drawn active in the
   overlay header: tapping it again closes the list. */
static void drawListToggleButton(bool active)
{
    const uint32_t border = active ? TH_ACCENT : TH_ACCENT_DIM;
    const uint32_t body = active ? TH_ACCENT : TH_TINT;
    const uint32_t ink = active ? TH_WHITE : TH_ACCENT;
    rdRect(LIST_BTN_X, LIST_BTN_Y, LIST_BTN_W, LIST_BTN_H, border);
    rdRect(LIST_BTN_X + 1.0f, LIST_BTN_Y + 1.0f, LIST_BTN_W - 2.0f,
           LIST_BTN_H - 2.0f, body);
    textSetSize(12);
    textDrawCenter("列表", LIST_BTN_X + LIST_BTN_W * 0.5f,
                   LIST_BTN_Y + 3.0f, ink);
}

static void drawMessageCard(const char *title, const char *l1, const char *l2,
                            const char *l3, const char *l4)
{
    drawCardFrame();
    textSetSize(18);
    textDrawCenter(title, UI_W * 0.5f, CARD_Y + 40.0f, TH_INK);
    textSetSize(14);
    if (l1) textDrawCenter(l1, UI_W * 0.5f, CARD_Y + 76.0f, TH_INK_DIM);
    if (l2) textDrawCenter(l2, UI_W * 0.5f, CARD_Y + 96.0f, TH_INK_DIM);
    if (l3) textDrawCenter(l3, UI_W * 0.5f, CARD_Y + 116.0f, TH_INK_DIM);
    if (l4) textDrawCenter(l4, UI_W * 0.5f, CARD_Y + 148.0f, TH_MUTED);
}

static void drawEmptyCard(void)
{
    /* v1.8: the empty state lists every scanned location so the user knows
       exactly where to drop the MP3s ("主机可见但阅读器里没有"). */
    drawCardFrame();
    textSetSize(18);
    textDrawCenter("没有找到 MP3", UI_W * 0.5f, CARD_Y + 24.0f, TH_INK);
    textSetSize(12);
    textDrawCenter("把 .mp3 放到 SD 卡以下目录（大小写均可）：",
                   UI_W * 0.5f, CARD_Y + 56.0f, TH_INK_DIM);
    textDrawCenter("已扫描目录：", UI_W * 0.5f, CARD_Y + 78.0f, TH_MUTED);
    textDrawCenter("/music（含一层子目录） · /mp3", UI_W * 0.5f,
                   CARD_Y + 96.0f, TH_ACCENT);
    textDrawCenter("/3ds/Reader/music · /books/传书", UI_W * 0.5f,
                   CARD_Y + 112.0f, TH_ACCENT);
    textDrawCenter("SD 卡根目录（一层）", UI_W * 0.5f, CARD_Y + 128.0f,
                   TH_ACCENT);
    textDrawCenter("也支持 WiFi 传书上传 MP3（自动存到 /music）",
                   UI_W * 0.5f, CARD_Y + 152.0f, TH_INK_DIM);
}

static void drawAudioErrorCard(void)
{
    drawCardFrame();
    textSetSize(18);
    textDrawCenter("音频不可用", UI_W * 0.5f, CARD_Y + 34.0f, TH_WARN);
    textSetSize(14);
    textDrawCenter("无法打开 3DS 声音服务（CSND）。", UI_W * 0.5f,
                   CARD_Y + 68.0f, TH_INK_DIM);
    textDrawCenter("模拟器可能没有音频输出；", UI_W * 0.5f,
                   CARD_Y + 90.0f, TH_INK_DIM);
    textDrawCenter("真机请检查 SD 卡与系统是否正常。", UI_W * 0.5f,
                   CARD_Y + 110.0f, TH_INK_DIM);
    textSetSize(12);
    textDrawCenter("关闭 MP3 同步模式即可继续阅读", UI_W * 0.5f,
                   CARD_Y + 152.0f, TH_MUTED);
}

void mp3DrawBottom(void)
{
    if (!rdReady())
        return;
    const bool tx = textReady();

    /* backdrop: same cream gradient as the other bottom screens */
    rdVGradient(0.0f, 0.0f, UI_W, UI_H, TH_BG, TH_BG_DEEP);

    if (!s_inited) {
        if (tx)
            drawMessageCard("MP3 未初始化", "播放器模块还没有初始化。",
                            "请返回书架后再试。", NULL, NULL);
        if (tx)
            drawFooter();
        return;
    }
    if (!s_csndReady) {
        if (tx)
            drawAudioErrorCard();
        if (tx)
            drawFooter();
        return;
    }
    if (s_trackCount <= 0) {
        if (tx)
            drawEmptyCard();
        if (tx)
            drawFooter();
        return;
    }

    /* v1.8: the playlist overlay replaces the player panel while it is open
       (drawing the covered player underneath would only waste old-3DS time). */
    if (s_playlistVisible) {
        if (tx)
            drawPlaylistOverlay();
        return;
    }

    drawCardFrame();

    /* header: title + track index + "列表" toggle */
    char counter[24];
    if (s_current >= 0 && s_current < s_trackCount)
        snprintf(counter, sizeof(counter), "%d/%d", s_current + 1, s_trackCount);
    else
        snprintf(counter, sizeof(counter), "-/%d", s_trackCount);
    if (tx) {
        drawHeader(counter);
        drawListToggleButton(false);
    }

    /* track name (ellipsis truncated) */
    const char *name = mp3DisplayName();
    if (tx) {
        textSetSize(18);
        if (name[0])
            mp3DrawTextEllipsized(name, CARD_X + CARD_PAD, NAME_Y,
                                  CARD_W - 2.0f * CARD_PAD, TH_INK);
        else
            textDraw("未选择曲目", CARD_X + CARD_PAD, NAME_Y, TH_MUTED);
    }

    /* progress bar + time labels (drag = seek preview) */
    const bool loading = (s_state == MP3_STATE_LOADING) && !s_dragActive;
    const bool dragging = s_dragActive;
    float pct = 0.0f;
    double shownPos = 0.0;
    if (dragging) {
        pct = (float)s_dragPercent / 100.0f;
        shownPos = s_durationSec * (double)s_dragPercent / 100.0;
    } else if (loading) {
        pct = (float)mp3LoadPercentNow() / 100.0f;
    } else if (s_durationSec > 0.01) {
        shownPos = mp3PositionSeconds();
        pct = (float)(shownPos / s_durationSec);
    }
    drawProgressBar(pct, loading, dragging);
    char posbuf[16] = "";
    if (tx) {
        textSetSize(12);
        if (dragging) {
            mp3FormatTime(shownPos, posbuf, sizeof(posbuf));
            textDraw(posbuf, CARD_X + CARD_PAD, TIME_Y, TH_ACCENT);
        } else if (loading) {
            char loadbuf[24];
            snprintf(loadbuf, sizeof(loadbuf), "载入 %d%%",
                     mp3LoadPercentNow());
            textDraw(loadbuf, CARD_X + CARD_PAD, TIME_Y, TH_ACCENT);
        } else {
            mp3FormatTime(shownPos, posbuf, sizeof(posbuf));
            textDraw(posbuf, CARD_X + CARD_PAD, TIME_Y, TH_INK_DIM);
        }
        char durbuf[16];
        mp3FormatTime(s_durationSec, durbuf, sizeof(durbuf));
        textDrawRight(durbuf, CARD_X + CARD_W - CARD_PAD, TIME_Y, TH_MUTED);
    }

    /* three buttons: previous / play-pause / next */
    const bool playing = (s_state == MP3_STATE_PLAYING && !s_paused);
    const char *playLabel = (playing || loading) ? "暂停" : "播放";
    if (tx) {
        drawButton(BTN1_X, "上一首", false, true);
        drawButton(BTN2_X, playLabel, true, true);
        drawButton(BTN3_X, "下一首", false, true);
    }

    /* mode line (drag preview / normal) + error line */
    if (tx) {
        textSetSize(14);
        if (dragging) {
            char hint[48];
            snprintf(hint, sizeof(hint), "松手跳到 %s", posbuf);
            textDrawCenter(hint, UI_W * 0.5f, MODE_Y, TH_WARN);
        } else {
            textDrawCenter("MP3 同步阅读 · 上屏继续阅读", UI_W * 0.5f, MODE_Y,
                           TH_ACCENT);
        }
        if (s_state == MP3_STATE_ERROR) {
            char err[96];
            snprintf(err, sizeof(err), "播放失败：%s",
                     s_error[0] ? s_error : "unknown");
            textSetSize(12);
            textDrawFit(err, CARD_X + CARD_PAD, ERRLINE_Y,
                        CARD_W - 2.0f * CARD_PAD, TH_WARN);
        }
    }

    if (tx)
        drawFooter();
}

/* ---- v1.8 playlist overlay drawing (physical 320x240, rotation 0) -------- */

static void mp3PlaylistEnsureVisible(void)
{
    if (s_playlistSel < s_playlistScroll)
        s_playlistScroll = s_playlistSel;
    else if (s_playlistSel >= s_playlistScroll + PL_ROWS)
        s_playlistScroll = s_playlistSel - PL_ROWS + 1;
    if (s_playlistScroll < 0)
        s_playlistScroll = 0;
    if (s_trackCount > PL_ROWS) {
        const int maxScroll = s_trackCount - PL_ROWS;
        if (s_playlistScroll > maxScroll)
            s_playlistScroll = maxScroll;
    } else {
        s_playlistScroll = 0;
    }
}

static void mp3PlaylistClampState(void)
{
    if (s_trackCount <= 0) {
        s_playlistSel = 0;
        s_playlistScroll = 0;
        return;
    }
    if (s_playlistSel < 0)
        s_playlistSel = 0;
    else if (s_playlistSel >= s_trackCount)
        s_playlistSel = s_trackCount - 1;
    mp3PlaylistEnsureVisible();
}

static void drawPlaylistOverlay(void)
{
    if (!s_playlistVisible)
        return;
    mp3PlaylistClampState();

    /* near-full-screen white card with a cream header strip (same card look as
       the other bottom panels); drawn instead of the player panel */
    rdRect(PL_X, PL_Y, PL_W, PL_H, TH_ACCENT_DIM);
    rdRect(PL_X + 1.0f, PL_Y + 1.0f, PL_W - 2.0f, PL_H - 2.0f, TH_CARD);
    rdRect(PL_X + 1.0f, PL_Y + 1.0f, PL_W - 2.0f, PL_HEAD_H - 1.0f, TH_BG_DEEP);
    rdHLine(PL_X + 2.0f, PL_Y + PL_HEAD_H, PL_W - 4.0f, TH_CARD_LINE);
    rdHLine(PL_X + 2.0f, PL_Y + PL_H - 2.0f, PL_W - 4.0f, TH_CARD_SHADOW);

    /* header: "播放列表 (当前/总数)" + the same 列表 toggle (tap = close) */
    const int cur = (s_current >= 0 && s_current < s_trackCount)
                        ? s_current + 1
                        : 0;
    char title[64];
    snprintf(title, sizeof(title), "播放列表 (%d/%d)", cur, s_trackCount);
    textSetSize(16);
    textDraw(title, PL_X + 10.0f, PL_Y + 7.0f, TH_ACCENT);
    drawListToggleButton(true);

    /* rows: number + ellipsized track name, current track in accent ink,
       highlighted row in the lavender selection tint with an accent bar */
    for (int i = 0; i < PL_ROWS; ++i) {
        const int idx = s_playlistScroll + i;
        if (idx >= s_trackCount)
            break;
        const float y = PL_LIST_Y + (float)i * PL_ROW_H;
        if (idx == s_playlistSel) {
            rdRect(PL_X + 3.0f, y - 1.0f, PL_W - 6.0f, PL_ROW_H - 2.0f, TH_TINT);
            rdRect(PL_X + 3.0f, y - 1.0f, 3.0f, PL_ROW_H - 2.0f, TH_ACCENT);
        }
        char num[8];
        snprintf(num, sizeof(num), "%d.", idx + 1);
        textSetSize(12);
        textDrawRight(num, PL_X + 32.0f, y + 4.0f, TH_MUTED);
        textSetSize(14);
        mp3DrawTextEllipsized(mp3TrackName(idx), PL_NAME_X, y + 3.0f,
                              PL_NAME_W,
                              (idx == s_current) ? TH_ACCENT : TH_INK);
    }

    /* scrollbar when more tracks than visible rows */
    if (s_trackCount > PL_ROWS) {
        const int maxScroll = s_trackCount - PL_ROWS;
        const float thumbH = PL_LIST_H * (float)PL_ROWS / (float)s_trackCount;
        const float thumbY = PL_LIST_Y +
                             (PL_LIST_H - thumbH) *
                                 (float)s_playlistScroll / (float)maxScroll;
        rdRect(PL_SCROLLBAR_X, PL_LIST_Y, 3.0f, PL_LIST_H, TH_CARD_LINE);
        rdRect(PL_SCROLLBAR_X, thumbY, 3.0f, thumbH, TH_ACCENT_DIM);
    }

    /* footer hint + selection counter (handy for screenshots/tests) */
    char hint[96];
    snprintf(hint, sizeof(hint), "A/点行 播放 · B 关闭 · ↑↓ 滚动  %d/%d",
             s_playlistSel + 1, s_trackCount);
    textSetSize(12);
    textDrawCenter(hint, UI_W * 0.5f, PL_HINT_Y, TH_INK_DIM);
}

/* ---- touch handling (physical bottom screen coordinates, rotation 0) ---- */

enum { MP3_BTN_NONE = 0, MP3_BTN_PREV, MP3_BTN_PLAY, MP3_BTN_NEXT };

static int uiButtonAt(int px, int py)
{
    if ((float)px >= BTN1_X && (float)px < BTN1_X + BTN_W &&
        (float)py >= BTN_Y && (float)py < BTN_Y + BTN_H)
        return MP3_BTN_PREV;
    if ((float)px >= BTN2_X && (float)px < BTN2_X + BTN_W &&
        (float)py >= BTN_Y && (float)py < BTN_Y + BTN_H)
        return MP3_BTN_PLAY;
    if ((float)px >= BTN3_X && (float)px < BTN3_X + BTN_W &&
        (float)py >= BTN_Y && (float)py < BTN_Y + BTN_H)
        return MP3_BTN_NEXT;
    return MP3_BTN_NONE;
}

static void uiExecuteButton(int button)
{
    switch (button) {
    case MP3_BTN_PREV:
        mp3Prev();
        break;
    case MP3_BTN_PLAY:
        mp3TogglePlay();
        break;
    case MP3_BTN_NEXT:
        mp3Next();
        break;
    default:
        break;
    }
}

/* v1.8: "列表" toggle hit box (physical px, padded for the stylus). */
static bool uiListButtonHit(int px, int py)
{
    return (float)px >= LIST_HIT_X0 && (float)px <= LIST_HIT_X1 &&
           (float)py >= LIST_HIT_Y0 && (float)py <= LIST_HIT_Y1;
}

/* A touch press: buttons act immediately (same as the v1.7 mp3HandleTouch),
   a press inside the progress bar hit box starts a seek drag preview. */
bool mp3TouchDown(int px, int py)
{
    if (!s_inited || !s_csndReady || s_trackCount <= 0)
        return false;
    /* Defensive: the playlist owns the touch surface while it is open (the
       reader integration routes there directly; this keeps the legacy path
       consistent too). */
    if (s_playlistVisible)
        return mp3PlaylistHandleTouch(px, py);
    if (uiListButtonHit(px, py)) {
        s_dragActive = false;
        mp3PlaylistOpen();
        return true;
    }

    const int button = uiButtonAt(px, py);
    if (button != MP3_BTN_NONE) {
        s_dragActive = false;
        uiExecuteButton(button);
        return true;
    }
    if (uiProgressHit(px, py) && mp3CanSeekNow()) {
        s_dragActive = true;
        s_dragPercent = mp3PercentFromPx(px);
        appLog("mp3: seek drag begin pct=%d", s_dragPercent);
        return true;
    }
    return false;
}

/* A touch move while dragging updates only the preview (no audio restart).
   px <= 0 (invalid/left the screen) keeps the last preview position. */
bool mp3TouchMove(int px, int py)
{
    (void)py;
    if (!s_dragActive)
        return false;
    if (px > 0)
        s_dragPercent = mp3PercentFromPx(px);
    return true;
}

/* A touch release commits the seek (stop hardware, reposition, refill).
   px <= 0 (libctru reports 0,0 on release) keeps the last drag preview. */
void mp3TouchUp(int px, int py)
{
    (void)py;
    if (!s_dragActive)
        return;
    if (px > 0)
        s_dragPercent = mp3PercentFromPx(px);
    const int pct = s_dragPercent;
    s_dragActive = false;
    appLog("mp3: seek drag end pct=%d", pct);
    mp3SeekPercent(pct);
}

/* Legacy v1.7 API: buttons only (kept for backward compatibility).  New
   integrations should forward down/move/up to the three functions above so the
   progress bar drag works. */
bool mp3HandleTouch(int px, int py)
{
    if (!s_inited || !s_csndReady || s_trackCount <= 0)
        return false;
    const int button = uiButtonAt(px, py);
    if (button != MP3_BTN_NONE) {
        uiExecuteButton(button);
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* v1.8 bottom-screen playlist API (contract: include/mp3_player.h)         */
/* ------------------------------------------------------------------------- */

static void mp3PlaylistMoveSel(int delta)
{
    if (s_trackCount <= 0)
        return;
    int sel = s_playlistSel + delta;
    if (sel < 0)
        sel = 0;
    else if (sel >= s_trackCount)
        sel = s_trackCount - 1;
    s_playlistSel = sel;
    mp3PlaylistEnsureVisible();
}

/* Plays the highlighted/clicked row.  The overlay stays open on purpose: the
   user can pick another song and closes the list with B / the 列表 button. */
static void mp3PlaylistPlayRow(int row)
{
    if (row < 0 || row >= s_trackCount)
        return;
    char filtered[48];
    mp3FilterAsciiName(s_tracks[row].name, filtered, sizeof(filtered));
    appLog("mp3: playlist select i=%d/name=%s", row + 1, filtered);
    s_playlistSel = row;
    mp3PlaylistEnsureVisible();
    mp3PlayIndex(row);
}

/* Row index for a physical y inside the list area; -1 outside. */
static int mp3PlaylistRowAt(int py)
{
    if ((float)py < PL_LIST_Y || (float)py >= PL_LIST_Y + PL_LIST_H)
        return -1;
    const int row = s_playlistScroll +
                    (int)(((float)py - PL_LIST_Y) / PL_ROW_H);
    if (row < 0 || row >= s_trackCount)
        return -1;
    return row;
}

bool mp3PlaylistOpen(void)
{
    if (!s_inited || !s_csndReady || s_trackCount <= 0)
        return false;
    if (s_playlistVisible)
        return true;
    s_playlistVisible = true;
    s_playlistSel = (s_current >= 0 && s_current < s_trackCount) ? s_current : 0;
    s_playlistScroll = 0;
    s_playlistTouchDown = false;
    s_playlistSwiped = false;
    s_dragActive = false;   /* a pending seek preview is cancelled by the list */
    mp3PlaylistEnsureVisible();
    appLog("mp3: playlist open count=%d", s_trackCount);
    return true;
}

void mp3PlaylistClose(void)
{
    if (!s_playlistVisible)
        return;
    s_playlistVisible = false;
    s_playlistTouchDown = false;
    s_playlistSwiped = false;
    appLog("mp3: playlist close");
}

bool mp3PlaylistVisible(void)
{
    return s_playlistVisible;
}

/* Key-down bitmask: B/SELECT close, UP/DOWN move the highlight one row,
   LEFT/RIGHT page by a screen, A plays the highlighted track.  START is left
   to the reader integration (it still opens the reading menu). */
bool mp3PlaylistHandleKey(u32 key)
{
    if (!s_playlistVisible || key == 0)
        return false;
    mp3PlaylistClampState();
    if (key & (KEY_B | KEY_SELECT)) {
        mp3PlaylistClose();
        return true;
    }
    if (key & KEY_UP) {
        mp3PlaylistMoveSel(-1);
        return true;
    }
    if (key & KEY_DOWN) {
        mp3PlaylistMoveSel(1);
        return true;
    }
    if (key & KEY_LEFT) {
        mp3PlaylistMoveSel(-PL_ROWS);
        return true;
    }
    if (key & KEY_RIGHT) {
        mp3PlaylistMoveSel(PL_ROWS);
        return true;
    }
    if (key & KEY_A) {
        mp3PlaylistPlayRow(s_playlistSel);
        return true;
    }
    return false;
}

/* Touch frames: px > 0 = press/move with physical coordinates, px <= 0 =
   release (libctru reports 0,0 then; same convention as mp3TouchUp).  A tap
   plays the row under the finger (or closes on the 列表 button), a vertical
   swipe moves the highlight one row per ~3/4 row pitch. */
bool mp3PlaylistHandleTouch(int px, int py)
{
    if (!s_playlistVisible)
        return false;
    mp3PlaylistClampState();
    if (px > 0) {
        if (!s_playlistTouchDown) {
            s_playlistTouchDown = true;
            s_playlistSwiped = false;
            s_playlistTouchPressX = px;
            s_playlistTouchPressY = py;
            s_playlistTouchAnchorY = py;
            return true;
        }
        const int step = (int)(PL_ROW_H * 0.75f);
        if (py <= s_playlistTouchAnchorY - step) {
            s_playlistTouchAnchorY = py;
            s_playlistSwiped = true;
            mp3PlaylistMoveSel(1);
        } else if (py >= s_playlistTouchAnchorY + step) {
            s_playlistTouchAnchorY = py;
            s_playlistSwiped = true;
            mp3PlaylistMoveSel(-1);
        }
        return true;
    }
    if (!s_playlistTouchDown)
        return false;
    s_playlistTouchDown = false;
    if (!s_playlistSwiped) {
        if (uiListButtonHit(s_playlistTouchPressX, s_playlistTouchPressY)) {
            mp3PlaylistClose();
        } else {
            const int row = mp3PlaylistRowAt(s_playlistTouchPressY);
            if (row >= 0)
                mp3PlaylistPlayRow(row);
        }
    }
    return true;
}
