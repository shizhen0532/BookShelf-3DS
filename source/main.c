/*
 * main.c - BookShelf 3DS entry point: graphics/romfs init, main loop, cleanup.
 *
 * Exit path: HOME/close requests are observed through aptMainLoop(); the app's
 * own "quit" flag (SELECT in the shelf, START menu -> 退出程序) is consumed
 * here. Nothing is drawn after the quit flag is set, and the APT loop is not
 * called again after that, so the console can return to the HOME menu cleanly.
 */
#include <3ds.h>
#include <stdio.h>

#include "app.h"

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    gfxInitDefault();
    gfxSet3D(false);

    if (R_FAILED(romfsInit())) {
        /* no assets: nothing sane can be drawn, just bail out */
        gfxExit();
        return 1;
    }
    if (!rdInit()) {
        romfsExit();
        gfxExit();
        return 1;
    }
    if (!appInit()) {
        appExit();
        rdExit();
        romfsExit();
        gfxExit();
        return 0;
    }

    while (aptMainLoop() && !g_app.quit) {
        hidScanInput();
        const u32 down = hidKeysDown();
        const u32 held = hidKeysHeld();
        touchPosition touch;
        hidTouchRead(&touch);

        appUpdate(down, held, &touch);
        if (g_app.quit) break;
        appDraw();          /* also swaps buffers (C3D_FrameEnd) */
        gspWaitForVBlank();
    }

    appExit();
    rdExit();
    romfsExit();
    gfxExit();
    return 0;
}
