/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The computer as the drive (app.c includes this): while the USB port is the computer's (SEQ off), tools/fm1_drive.py
 * serves a rekordbox drive (an image, or one it makes of a mounted USB drive's export) over USB-MIDI SysEx, and the
 * FM-1 reads its sectors as it reads a USB drive's. For when there is no powered hub at hand.
 *
 *   computer -> FM-1   F0 7D 46 44 48 s0 s1 s2 s3 s4 F7        "H": a drive is there, s its sectors (5 x 7 bits, low
 *                                                               first); again every second while it is
 *                      F0 7D 46 44 58 F7                        "X": the drive is gone
 *                      F0 7D 46 44 44 tag i d.. F7              "D": chunk i (0..n-1) of request tag, its 512 bytes
 *                                                               7 in 8 (each group: a byte of the next 7 bytes' top
 *                                                               bits, bit k for byte k, then their low 7 bits): 586
 *                      F0 7D 46 44 53 tag h s0..s4 F7           "S": the file of open request tag is handle h (0: not
 *                                                               there), s bytes long
 *   FM-1 -> computer   F0 7D 46 44 52 tag l0 l1 l2 l3 l4 n F7   "R": n sectors (1..PC_MAX) from LBA l (5 x 7 bits)
 *                      F0 7D 46 44 4F tag p.. F7                "O": open a track's audio file, its path on the drive
 *                                                               (UTF-8, 7 in 8): the computer may convert it to MP3 first
 *                      F0 7D 46 44 47 tag h o0..o4 n F7         "G": n x 512 bytes (1..PC_FMAX) of file h from byte o; the
 *                                                               last chunk past the file's end is zeros
 *
 * The data frames are taken byte by byte in the USB interrupt (APP_SYSEX_BYTE) straight into the reader's buffer: the
 * main loop waits in pc_read (letting WiFi's tasks run) and never has to see them. A track's audio (audio.c) is read
 * the same way into a second buffer, without waiting: started, then looked at (pc_get_start, pc_get_poll). */
#define PC_MAX 8u                        /* sectors a request */
#define PC_FMAX 16u                      /* a file's chunks a request */
#define PC_WAIT_MS 1500u
#define PC_TRIES 4
#define PC_OPEN_MS 120000u               /* an open: the computer may convert the file first */

static const uint8_t PC_HDR[3] = {0x7D, 0x46, 0x44};
typedef struct {                         /* a request waited for: 0 the sectors (pc_read), 1 a file's bytes (audio) */
    volatile uint8_t tag;                /* (0: none) */
    uint8_t *volatile dst;               /* its buffer, n chunks */
    volatile uint32_t n, done;           /* chunks asked; those whole (bit i) */
} pc_slot_t;
static struct {
    /* the interrupt's: the frame being read */
    uint16_t pos, w;
    uint8_t on, kind, g, msb, idx, k, hb[7];
    uint8_t *out;
    /* shared */
    pc_slot_t s[2];
    volatile uint32_t blocks, hello_ms;  /* the drive's sectors (0: none), its last "H" */
    volatile uint8_t o_tag, o_h, o_got;  /* an open's answer */
    volatile uint32_t o_size;
    /* the main loop's */
    uint8_t next_tag, lost;
    uint32_t session, lost_ms;
    char diag[28];
    uint8_t g_h, g_try, g_n;             /* the file read going on: its handle, tries, chunks */
    uint32_t g_off, g_ms;
    uint8_t o_wait;                      /* an open going on: its tag */
    uint32_t o_ms;
} pc;

static uint8_t pc_new_tag(void)
{
    pc.next_tag = (uint8_t)(pc.next_tag % 127u + 1u);
    return pc.next_tag;
}

void app_sysex_byte(uint8_t b)
{
    uint32_t p;
    if (b == 0xF0u) {
        pc.on = 1;
        pc.pos = 0;
        pc.out = 0;
        return;
    }
    if (!pc.on)
        return;
    if (b == 0xF7u) {
        pc.on = 0;
        if (pc.kind == 'H' && pc.pos == 9u) {
            pc.blocks = (uint32_t)pc.hb[0] | (uint32_t)pc.hb[1] << 7 | (uint32_t)pc.hb[2] << 14 |
                        (uint32_t)pc.hb[3] << 21 | (uint32_t)pc.hb[4] << 28;
            pc.hello_ms = plat_ms() | 1u;
        } else if (pc.kind == 'X' && pc.pos == 4u) {
            pc.blocks = 0;
            pc.hello_ms = 0;
        } else if (pc.kind == 'S' && pc.pos == 11u) {
            pc.o_tag = pc.hb[0];
            pc.o_h = pc.hb[1];
            pc.o_size = (uint32_t)pc.hb[2] | (uint32_t)pc.hb[3] << 7 | (uint32_t)pc.hb[4] << 14 |
                        (uint32_t)pc.hb[5] << 21 | (uint32_t)pc.hb[6] << 28;
            pc.o_got = 1;
        } else if (pc.kind == 'D' && pc.out && pc.w == 512u && pc.s[pc.k].dst)
            pc.s[pc.k].done |= 1u << pc.idx;
        else
            return;
        if (pc.blocks && pc.kind != 'X')  /* any whole frame says the computer is there: its "H" can wait behind a
                                          * long answer (a library's sectors, a track's audio) past pc_poll's 3.5 s, and
                                          * the drive was let go (the library read again, an open refused: NO COMPUTER) */
            pc.hello_ms = plat_ms() | 1u;
        return;
    }
    p = pc.pos++;
    if (p < 3u) {
        if (b != PC_HDR[p])
            pc.on = 0;
        return;
    }
    if (p == 3u) {
        pc.kind = b;
        pc.w = pc.g = 0;
        return;
    }
    if (pc.kind == 'H' || pc.kind == 'S') {
        if (p - 4u < 7u)
            pc.hb[p - 4u] = b;
        return;
    }
    if (pc.kind != 'D') {
        pc.on = 0;
        return;
    }
    if (p == 4u) {
        if (b && b == pc.s[0].tag && pc.s[0].dst)
            pc.k = 0;
        else if (b && b == pc.s[1].tag && pc.s[1].dst)
            pc.k = 1;
        else
            pc.on = 0;
        return;
    }
    if (p == 5u) {
        if (b >= pc.s[pc.k].n)
            pc.on = 0;
        else
            pc.idx = b, pc.out = pc.s[pc.k].dst + 512u * b;
        return;
    }
    if (pc.w >= 512u) {
        pc.on = 0;
        return;
    }
    if (pc.g == 0u)
        pc.msb = b;
    else
        pc.out[pc.w++] = (uint8_t)(b | ((pc.msb >> (pc.g - 1u)) & 1u) << 7);
    pc.g = pc.g == 7u ? 0u : (uint8_t)(pc.g + 1u);
}

/* the frames the platform hands over in the main loop: ours were read already, byte by byte */
int app_sysex(const uint8_t *p, uint32_t n)
{
    return n >= 3u && p[0] == PC_HDR[0] && p[1] == PC_HDR[1] && p[2] == PC_HDR[2];
}

/* our frames waiting in felucca-bsp's SysEx buffer for the main loop (which is here, waiting): let go at once. It holds
 * one data frame only, and while one waits the USB holds the next back (ep1_take: sx_fits) */
static void pc_drain(void)
{
#if !defined PLAT_HOST && FELUCCA_OTA
    const uint8_t *p;
    uint32_t n;
    while (ota_frame_get(&p, &n) && app_sysex(p, n))
        ota_frame_done();
#endif
}

static void pc_diag(const char *t, int32_t v)
{
    uint32_t n = 0, u;
    char d[12];
    int k = 0;
    while (*t && n < sizeof pc.diag - 13u)
        pc.diag[n++] = *t++;
    if (v >= 0) {
        pc.diag[n++] = ' ';
        u = (uint32_t)v;
        do
            d[k++] = (char)('0' + u % 10u);
        while (u /= 10u);
        while (k)
            pc.diag[n++] = d[--k];
    }
    pc.diag[n] = 0;
}

/* 0 none, 2 a drive served (as msc_poll) */
static int pc_poll(void)
{
    uint32_t s = plat_usb_session(), h = pc.hello_ms;
    if (s != pc.session) {               /* a new computer: its drive is not the last one's */
        pc.session = s;
        pc.blocks = 0;
        pc.hello_ms = 0;
        pc.lost = 0;
    }
    if (!s) {
        pc_diag("NO COMPUTER", -1);
        return 0;
    }
    if (!pc.blocks || !h || (int32_t)(plat_ms() - h) > 3500) {
        pc_diag(pc.lost ? "COMPUTER STOPPED ANSWERING" : "ON THE MAC: FM1_DRIVE.PY", -1);
        return 0;
    }
    if (pc.lost) {                       /* a read failed: the drive is let go, tried again 3 s later */
        if ((uint32_t)(plat_ms() - pc.lost_ms) < 3000u)
            return 0;
        pc.lost = 0;
    }
    pc_diag("COMPUTER, MB", (int32_t)(pc.blocks / 2048u));
    return 2;
}

static void pc_stop(int k)              /* slot k waits no more (a frame of it being read: dropped from here) */
{
    uint32_t f = plat_lock();
    if (pc.on && pc.kind == 'D' && pc.k == k)
        pc.on = 0;
    pc.s[k].tag = 0;
    pc.s[k].dst = 0;
    plat_unlock(f);
}

static int pc_chunk(uint32_t lba, uint32_t n, uint8_t *buf)
{
    uint8_t f[13];
    int t;
    for (t = 0; t < PC_TRIES; t++) {
        uint32_t t0, want = (1u << n) - 1u;
        uint8_t tag = pc_new_tag();
        pc.s[0].n = n;
        pc.s[0].done = 0;
        pc.s[0].dst = buf;
        pc.s[0].tag = tag;
        pc_drain();
        f[0] = 0xF0, f[1] = 0x7D, f[2] = 0x46, f[3] = 0x44, f[4] = 'R', f[5] = tag;
        f[6] = (uint8_t)(lba & 0x7Fu), f[7] = (uint8_t)(lba >> 7 & 0x7Fu), f[8] = (uint8_t)(lba >> 14 & 0x7Fu);
        f[9] = (uint8_t)(lba >> 21 & 0x7Fu), f[10] = (uint8_t)(lba >> 28 & 0x0Fu), f[11] = (uint8_t)n, f[12] = 0xF7;
        if (plat_sysex_send(f, sizeof f)) {
            pc_stop(0);
            return -1;                   /* (no computer) */
        }
        t0 = plat_ms();
        while (pc.s[0].done != want && (uint32_t)(plat_ms() - t0) < PC_WAIT_MS) {
            pc_drain();
            midi_drop();                 /* (app.c: MIDI in, let go, or it holds the USB back) */
#ifndef PLAT_HOST
            fm1_wdt_feed();
#endif
            plat_yield();                /* WiFi's tasks (the packets) go on meanwhile; the audio decodes (app_yield) */
        }
        if (pc.s[0].done == want) {
            pc_stop(0);
            return 0;
        }
        pc_stop(0);
    }
    return -1;
}

static int pc_read(void *ctx, uint32_t lba, uint32_t count, uint8_t *buf)
{
    (void)ctx;
    if (!pc.blocks || pc.lost || lba >= pc.blocks || count > pc.blocks - lba)
        return -1;
    while (count) {
        uint32_t n = count < PC_MAX ? count : PC_MAX;
        if (pc_chunk(lba, n, buf)) {
            pc.lost = 1;
            pc.lost_ms = plat_ms();
            pc_diag("READ FAILED AT", (int32_t)lba);
            return -1;
        }
        lba += n;
        buf += 512u * n;
        count -= n;
    }
    return 0;
}

static const char *pc_diag_text(void) { return pc.diag; }

/* ---------------------------------------------------------------- a track's audio file --- */
static int pc_there(void) { return pc_poll() == 2; }

/* the open of `path` asked (an answer awaited: pc_open_poll); 0 = asked */
static int pc_open_start(const char *path)
{
    uint8_t f[4 + 1 + 1 + 192 + 1];
    uint32_t n = 0, i, k, m = (uint32_t)strlen(path);
    if (!pc_there() || m > 160u || pc.o_wait)
        return -1;                       /* (pc.o_wait: another open waits for its answer) */
    pc.o_wait = pc_new_tag();
    pc.o_got = 0;
    pc.o_ms = plat_ms();
    f[n++] = 0xF0, f[n++] = 0x7D, f[n++] = 0x46, f[n++] = 0x44, f[n++] = 'O', f[n++] = pc.o_wait;
    for (i = 0; i < m; i += 7) {         /* 7 in 8: the top bits first */
        uint8_t g = 0;
        for (k = 0; k < 7u && i + k < m; k++)
            g |= (uint8_t)((((uint8_t)path[i + k]) >> 7) << k);
        f[n++] = g;
        for (k = 0; k < 7u && i + k < m; k++)
            f[n++] = (uint8_t)path[i + k] & 0x7Fu;
    }
    f[n++] = 0xF7;
    if (plat_sysex_send(f, n)) {
        pc.o_wait = 0;
        return -1;
    }
    return 0;
}

static void pc_open_cancel(void) { pc.o_wait = 0; }   /* the open's answer awaited no more (its deck let it go) */

/* 0 waiting; 1 open (*h, *size); -1 not there, no answer or the computer gone */
static int pc_open_poll(uint8_t *h, uint32_t *size)
{
    if (!pc.o_wait)
        return -1;
    if (pc.o_got && pc.o_tag == pc.o_wait) {
        pc.o_wait = 0;
        *h = pc.o_h;
        *size = pc.o_size;
        return pc.o_h ? 1 : -1;
    }
    if (!pc.blocks || (uint32_t)(plat_ms() - pc.o_ms) > PC_OPEN_MS) {
        pc.o_wait = 0;
        return -1;
    }
    return 0;
}

static int pc_get_send(void)
{
    uint8_t f[14];
    uint8_t tag = pc_new_tag();
    pc.s[1].done = 0;
    pc.s[1].tag = tag;
    pc.g_ms = plat_ms();
    f[0] = 0xF0, f[1] = 0x7D, f[2] = 0x46, f[3] = 0x44, f[4] = 'G', f[5] = tag, f[6] = pc.g_h;
    f[7] = (uint8_t)(pc.g_off & 0x7Fu), f[8] = (uint8_t)(pc.g_off >> 7 & 0x7Fu), f[9] = (uint8_t)(pc.g_off >> 14 & 0x7Fu);
    f[10] = (uint8_t)(pc.g_off >> 21 & 0x7Fu), f[11] = (uint8_t)(pc.g_off >> 28 & 0x0Fu), f[12] = pc.g_n, f[13] = 0xF7;
    return plat_sysex_send(f, sizeof f);
}

/* n x 512 bytes of file h from byte off into buf, asked (pc_get_poll says when they are there); 0 = asked */
static int pc_get_start(uint8_t h, uint32_t off, uint32_t n, uint8_t *buf)
{
    if (pc.s[1].dst || !n || n > PC_FMAX || !pc_there())
        return -1;
    pc.g_h = h, pc.g_off = off, pc.g_n = (uint8_t)n, pc.g_try = 0;
    pc.s[1].n = n;
    pc.s[1].dst = buf;
    if (pc_get_send()) {
        pc_stop(1);
        return -1;
    }
    return 0;
}

/* 0 on the way; 1 there (and the slot free again); -1 failed (tried PC_TRIES times; the slot free) */
static int pc_get_poll(void)
{
    if (!pc.s[1].dst)
        return -1;
    pc_drain();
    if (pc.s[1].done == (1u << pc.s[1].n) - 1u) {
        pc_stop(1);
        return 1;
    }
    if ((uint32_t)(plat_ms() - pc.g_ms) < PC_WAIT_MS)
        return 0;
    if (++pc.g_try >= PC_TRIES || pc_get_send()) {
        pc_stop(1);
        return -1;
    }
    return 0;
}

static void pc_get_cancel(void) { pc_stop(1); }
