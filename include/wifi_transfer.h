#pragma once
/*
 * wifi_transfer.h - v1.7 WiFi file transfer screen for BookShelf 3DS.
 * Ownership: wifi teammate (source/wifi_transfer.c).
 *
 * Runs a tiny non-blocking HTTP server on port 8080 while the user is on the
 * WiFi screen: the 3DS shows a QR code + URL, a phone on the same Wi-Fi opens
 * the embedded mobile page, uploads books to sdmc:/books/传书/ (or MP3s to
 * sdmc:/music/) and downloads books from the SD card.
 *
 * Lifecycle (called by app.c):
 *   appInit        -> wifiTransferInit()
 *   shelf menu     -> wifiTransferEnter()   (may block < 1 s, async from there)
 *   every frame    -> wifiTransferUpdate(), wifiTransferDrawTop/Bottom()
 *   leave screen   -> wifiTransferLeave()
 *   appExit        -> wifiTransferExit()
 *
 * socInit() can fail (emulator / no Wi-Fi): the module then shows a readable
 * error screen and B still returns to the shelf; it never crashes.
 */
#include <3ds.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void wifiTransferInit(void);     /* appInit 调用；不联网，只清状态 */
void wifiTransferExit(void);     /* appExit 调用 */
void wifiTransferEnter(void);    /* 进入界面：异步 socInit + 起服务器（可阻塞 <1s，画"连接中") */
void wifiTransferLeave(void);    /* 停止服务器 / socExit / 释放缓冲 */
void wifiTransferUpdate(u32 down, u32 held, const touchPosition *touch); /* 每帧 */
void wifiTransferDrawTop(void);    /* rotation 0 */
void wifiTransferDrawBottom(void); /* rotation 0 */
bool wifiTransferWantsExit(void);  /* B / 返回按钮：Lead 切回书架 */

/* 测试/日志用（ASCII token）：off/connecting/ready/error；URL 形如 http://192.168.1.116:8080/ */
const char *wifiTransferStatusToken(void);
const char *wifiTransferUrl(void);
int  wifiTransferReceivedCount(void);   /* 本次进入界面后成功接收的文件数 */

#ifdef __cplusplus
}
#endif
