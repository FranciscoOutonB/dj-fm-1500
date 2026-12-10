/* SPDX-License-Identifier: MPL-2.0 */
/* pcdrive.c's interrupt side against tools/fm1_drive.py's frames (tools/pcdrive_test.sh): the hello, and sectors 0..3
 * of request tag 5 decoded byte for byte into the reader's buffer, as the image has them */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32_t now_ms = 1000;
static uint32_t plat_ms(void) { return now_ms; }
static uint32_t plat_usb_session(void) { return 1; }
static int plat_sysex_send(const uint8_t *f, uint32_t n) { (void)f, (void)n; return 0; }
static void plat_yield(void) {}
static void midi_drop(void) {}
static uint32_t plat_lock(void) { return 0; }
static void plat_unlock(uint32_t f) { (void)f; }
#define PLAT_HOST
#include "pcdrive.c"

int main(int argc, char **argv)
{
    static uint8_t buf[4 * 512], want[4 * 512];
    FILE *ff, *img;
    (void)pc_open_cancel;                /* (audio.c's, not this test's) */
    unsigned v;
    long size;
    if (argc != 3 || !(ff = fopen(argv[1], "r")) || !(img = fopen(argv[2], "rb")))
        return fprintf(stderr, "usage: pcdrive_test FRAMES IMAGE\n"), 2;
    fseek(img, 0, SEEK_END);
    size = ftell(img);
    fseek(img, 0, SEEK_SET);
    if (fread(want, 1, sizeof want, img) != sizeof want)
        return fprintf(stderr, "image too small\n"), 1;
    (void)pc_read, (void)pc_diag_text, (void)pc_open_start, (void)pc_open_poll, (void)pc_get_start, (void)pc_get_poll,
        (void)pc_get_cancel;
    pc_poll();                           /* (the computer's session seen first, as on the FM-1) */
    pc.s[0].tag = 5, pc.s[0].dst = buf, pc.s[0].n = 4, pc.s[0].done = 0;
    app_sysex_byte(0x55);                /* (stray bytes outside a frame: ignored) */
    while (fscanf(ff, "%x", &v) == 1)
        app_sysex_byte((uint8_t)v);
    if (pc.blocks != (uint32_t)(size / 512))
        return fprintf(stderr, "hello: %u sectors, want %ld\n", (unsigned)pc.blocks, size / 512), 1;
    if (pc_poll() != 2)
        return fprintf(stderr, "poll: no drive\n"), 1;
    if (pc.s[0].done != 15u || memcmp(buf, want, sizeof want))
        return fprintf(stderr, "sectors: done %x, %s\n", (unsigned)pc.s[0].done,
                       memcmp(buf, want, sizeof want) ? "differ" : "same"), 1;
    pc.s[0].tag = 6;                          /* a frame for another request: not taken */
    memset(buf, 0, sizeof buf);
    pc.s[0].done = 0;
    rewind(ff);
    while (fscanf(ff, "%x", &v) == 1)
        app_sysex_byte((uint8_t)v);
    if (pc.s[0].done || buf[0] || buf[511])
        return fprintf(stderr, "a stale request's frames were taken\n"), 1;
    now_ms += 4000;                      /* no hello for 4 s: the drive is gone */
    if (pc_poll() != 0)
        return fprintf(stderr, "poll: drive kept without hellos\n"), 1;
    printf("pcdrive: hello %u sectors, 4 sectors decoded, stale frames refused, ok\n", (unsigned)pc.blocks);
    return 0;
}
