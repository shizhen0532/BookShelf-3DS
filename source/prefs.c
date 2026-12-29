/*
 * prefs.c - reader settings persistence (sdmc:/3ds/Reader/config.txt).
 * Simple key=value text file; unknown keys ignored; corrupt file -> defaults.
 *
 * v1.4: config format version 3. Existing configs (version 1/2, written by
 * v1.1-v1.3) are migrated to the new default classification mode ("自动分类",
 * one virtual folder per recognised book series) unless the user picks the
 * folder mode explicitly afterwards.
 */
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define APP_CFG_VERSION 4

static void prefsDefaults(Prefs *p)
{
    memset(p, 0, sizeof(*p));
    p->font_px = 16;
    p->rotation = 0;
    p->last_path[0] = 0;
    p->last_percent = 0;
    p->cat_mode = 1;              /* v1.4 default: automatic series folders */
    p->last_cat[0] = 0;
    p->mp3_mode = 0;              /* v1.7: MP3 sync-reading mode starts off */
    p->version = APP_CFG_VERSION;
}

void prefsLoad(Prefs *p)
{
    prefsDefaults(p);
    FILE *f = fopen(APP_CFG_PATH, "rb");
    if (!f) return;
    char line[512];
    int found_cat_mode = 0;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = line;
        char *val = eq + 1;
        while (*key == ' ' || *key == '\t') key++;
        while (*val == ' ' || *val == '\t') val++;
        size_t n = strlen(val);
        while (n > 0 && (val[n - 1] == '\n' || val[n - 1] == '\r' || val[n - 1] == ' ')) val[--n] = 0;
        if (!strcmp(key, "version")) {
            int v = atoi(val);
            if (v > 0) p->version = v;
        } else if (!strcmp(key, "font_px")) {
            int v = atoi(val);
            if (v < 12) v = 12;
            if (v > 20) v = 20;
            p->font_px = v;
        } else if (!strcmp(key, "rotation")) {
            int v = atoi(val) % 360;
            if (v < 0) v += 360;
            p->rotation = (v / 90 % 4) * 90;
        } else if (!strcmp(key, "last_path")) {
            snprintf(p->last_path, sizeof(p->last_path), "%s", val);
        } else if (!strcmp(key, "last_percent")) {
            int v = atoi(val);
            if (v < 0) v = 0;
            if (v > 100) v = 100;
            p->last_percent = v;
        } else if (!strcmp(key, "cat_mode")) {
            p->cat_mode = atoi(val) ? 1 : 0;
            found_cat_mode = 1;
        } else if (!strcmp(key, "last_cat")) {
            snprintf(p->last_cat, sizeof(p->last_cat), "%s", val);
        } else if (!strcmp(key, "mp3_mode")) {
            p->mp3_mode = atoi(val) ? 1 : 0;
        }
    }
    fclose(f);
    /* Migration: configs older than format 3 get the new auto classification
     * default; v3 -> v4 only adds the mp3_mode key (default off). */
    if (p->version < 3) {
        p->cat_mode = 1;
        p->version = 3;
        appLog("prefs: migrated config v1/v2 -> v3 (cat_mode=%d)", p->cat_mode);
    }
    if (p->version < APP_CFG_VERSION) {
        if (p->version < 3) p->cat_mode = 1;
        p->version = APP_CFG_VERSION;
        appLog("prefs: migrated config -> v%d (mp3_mode=%d)", APP_CFG_VERSION,
               p->mp3_mode);
    }
    (void)found_cat_mode;
}

void prefsSave(const Prefs *p)
{
    FILE *f = fopen(APP_CFG_PATH, "wb");
    if (!f) return;
    fprintf(f, "version=%d\nfont_px=%d\nrotation=%d\nlast_path=%s\n"
               "last_percent=%d\ncat_mode=%d\nlast_cat=%s\nmp3_mode=%d\n",
            APP_CFG_VERSION, p->font_px, p->rotation, p->last_path,
            p->last_percent, p->cat_mode, p->last_cat, p->mp3_mode);
    fclose(f);
}
