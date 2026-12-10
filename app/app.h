/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* DJ-FM 1500 for the M-VAVE FM-1: two virtual players, with a mixer, on a Pro DJ Link network, over WiFi, playing the tracks
 * of rekordbox USB drives read through a powered USB hub. The pocket version of Foton Decks (Foton's FotonDecks app):
 * keep-alives, status, beats and precise position as the players send them, so lighting software (Foton's DJ Link
 * panel, R3NE, others) follows the BPM, the beat and the position. Each deck plays its track's MP3 (audio.c) into the
 * FM-1's output, the decks added; a click on the beat too, if wanted.
 *
 * Compatible with Pro DJ Link. Not affiliated with or endorsed by AlphaTheta / Pioneer DJ. Pioneer DJ,
 * rekordbox and PRO DJ LINK are trademarks of their respective owners, named only to say what this works with. The
 * players announce themselves as "DJ-FM 1500", never as a Pioneer model. */
#pragma once
#include <stdint.h>
#include "plat.h"

#define APP_NAME "DJ-FM 1500"
#define APP_SPLASH_RGB RGB(255, 140, 40)
#define APP_BLOCK 256u
#define APP_CANVAS_PX (240u * 48u)       /* a strip at a time: WiFi's buffers need the pool (gfx.c) */
#define APP_BIG_FONT FONT_M


/* the store: the panel's calibration, the radio's (OBJ_BLE), the networks kept (OBJ_WIFI), our settings */
enum { OBJ_PANEL, OBJ_BLE, OBJ_WIFI, OBJ_SET, OBJ_NOBJ };
#define APP_STORE_MAP {0xDC000u, 0xDE000u, 0xDA000u, 0xD8000u}

/* felucca-bsp's USB host (patches/0001): a device that is not MIDI is offered to us (a USB drive: usbmsc.c), and
 * its waits let WiFi's tasks run (the packets go on while the drive is read) */
#define FELUCCA_USB_HOST_OTHER app_usb_other
#define FELUCCA_USB_HOST_BEGIN app_usb_begin
#define FELUCCA_USB_HOST_YIELD plat_yield
int app_usb_other(uint8_t addr, uint8_t mps, const uint8_t *cfg, uint32_t len);
void app_usb_begin(void);

/* the computer as the drive (pcdrive.c, tools/fm1_drive.py): its SysEx, the sectors taken byte by byte */
#define APP_SYSEX
#define APP_SYSEX_BYTE
#define APP_RESTART                      /* plat_restart: SEQ back from the hub restarts onto the computer */
int app_sysex(const uint8_t *p, uint32_t n);
void app_sysex_byte(uint8_t b);

/* the tracks' sound decodes inside the platform's waits too (a drive's reads): audio.c */
#define APP_YIELD
void app_yield(void);

/* the contract: the platform calls these */
void app_init(void);
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12);
void app_panic(void);
void app_ui_init(void);
void app_frame(void);
void app_input_only(void);
void app_say(const char *a, const char *b);

/* the host simulator: the network in a script, a USB drive from a disk image (app.c) */
#define APP_HOST_MS
#define APP_HOST_CMD
#define APP_HOST_EXPECT
void app_host_ms(void);
int app_host_cmd(const char *cmd, const char *a, const char *b, const char *c, const char *d);
int app_expect(const char *what, int *got);

/* net.c (built apart, with lwIP's headers): the players' datagrams in a task of their own */
int net_start(void);                     /* 0 = running */
uint32_t net_errors(void);
