/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The decks' effects, in the render (32-bit integers, no 64-bit multiply): ECHO and REVERB share one buffer (FX_BUF
 * bytes, from the cache's ways used as RAM: one deck's at a time, the last to ask for it), lo-fi on purpose (the echo
 * at 11 kHz in 8 companded bits, the reverb at 22 kHz); the PHASER each deck its own, no buffer. A key held: the
 * effect fed; let go: the echo's and the reverb's tails ring out, the phaser goes at once. The ROLL is the deck's own
 * (app.c: a short loop while the track runs on underneath). Included by audio.c, before the channel's output. */
#define FX_BUF 8192u
enum { FX_OFF, FX_ECHO, FX_REV, FX_PHASER };

typedef struct {
    volatile uint8_t kind, on;           /* the effect; its input open (its key held) */
    volatile uint32_t len;               /* ECHO: the delay in 11025 Hz samples; REVERB: its size 0..2; PHASER: rate 0..1 */
    int32_t px[2][4], py[2][4], pfb[2];  /* the phaser's stages, each side */
    uint32_t ph;                         /* its sweep */
} fx_ch_t;
static fx_ch_t fxc[AU_VOICES];
static volatile int32_t fx_wet = 2867;   /* 0..4096: how much of the effect (FX held + ALGO) */
static uint8_t *fx_mem;                  /* FX_BUF bytes; 0: no echo nor reverb */
static volatile int8_t fx_owner = -1;    /* the deck whose echo or reverb has the buffer */
static volatile uint8_t fx_clear;        /* the buffer to be emptied first (a new owner or effect) */

static const uint16_t RV_C[4] = {557, 593, 641, 677}, RV_A[2] = {277, 219};   /* (Freeverb's at half the rate) */
#define RV_N (557 + 593 + 641 + 677 + 277 + 219)
static const int32_t RV_FB[3] = {2949, 3359, 3686};   /* the size's feedback (Q12): short, medium, long */
static struct {
    int32_t acc;                         /* the input summed to the low rate */
    uint32_t n, w;                       /* frames summed; the echo's place */
    int32_t prev, cur;                   /* the low rate's last two outputs (between them: interpolated) */
    int32_t lp[4];                       /* the reverb's combs' damping */
    uint16_t ci[4], ai[2];               /* their places */
} fxs;

static uint32_t fx_isqrt(uint32_t v)
{
    uint32_t r = 0, b = 1u << 14;
    while (b) {
        if ((r + b) * (r + b) <= v)
            r += b;
        b >>= 1;
    }
    return r;
}
static int8_t fx_enc(int32_t x)          /* 16 bits in 8: the square root's steps (fine when quiet) */
{
    uint32_t m = (uint32_t)(x < 0 ? -x : x) >> 1;
    uint32_t c = fx_isqrt(m > 16383u ? 16383u : m);
    if (c > 127u)
        c = 127u;
    return (int8_t)(x < 0 ? -(int32_t)c : (int32_t)c);
}
static int32_t fx_dec(int8_t c)
{
    int32_t m = (int32_t)c * c * 2 + (c < 0 ? -c : c);
    return c < 0 ? -m : m;
}
static int32_t fx_sat(int32_t x) { return x > 32767 ? 32767 : x < -32768 ? -32768 : x; }

/* one low-rate sample of the echo or the reverb: x in, the wet out */
static int32_t fx_echo(int32_t x, uint32_t len)
{
    int8_t *b = (int8_t *)fx_mem;
    int32_t y;
    if (len < 16u)
        len = 16u;
    if (len > FX_BUF)
        len = FX_BUF;
    if (fxs.w >= len)
        fxs.w = 0;
    y = fx_dec(b[fxs.w]);
    b[fxs.w] = fx_enc(fx_sat(x + ((y * 2458) >> 12)));   /* (feedback 0.6: the repeats fall away) */
    fxs.w++;
    return y;
}
static int32_t fx_rev(int32_t x, uint32_t size)
{
    int16_t *b = (int16_t *)fx_mem, *p = b;
    int32_t in = x >> 2, out = 0, fb = RV_FB[size > 2u ? 2u : size];
    int i;
    for (i = 0; i < 4; i++) {            /* four combs, damped */
        int32_t y = p[fxs.ci[i]];
        fxs.lp[i] = y + (((fxs.lp[i] - y) * 1229) >> 12);
        p[fxs.ci[i]] = (int16_t)fx_sat(in + ((fxs.lp[i] * fb) >> 12));
        if (++fxs.ci[i] >= RV_C[i])
            fxs.ci[i] = 0;
        out += y;
        p += RV_C[i];
    }
    for (i = 0; i < 2; i++) {            /* two all-passes */
        int32_t bo = p[fxs.ai[i]];
        p[fxs.ai[i]] = (int16_t)fx_sat(out + (bo >> 1));
        out = bo - out;
        if (++fxs.ai[i] >= RV_A[i])
            fxs.ai[i] = 0;
        p += RV_A[i];
    }
    return out;
}

/* deck k's frame (16-bit scale), through its effect */
static void fx_frame(int k, int32_t *l, int32_t *r)
{
    fx_ch_t *f = &fxc[k];
    int kind = f->kind;
    if (kind == FX_PHASER) {
        uint32_t tri = f->ph >> 16;      /* the sweep, a triangle 0..65535 */
        int32_t a, s;
        tri = tri & 0x8000u ? (0xFFFFu - tri) << 1 : tri << 1;
        a = 2253 + (int32_t)((tri * 1720u) >> 16);   /* the all-passes' coefficient, 0.55 .. 0.97 (Q12) */
        f->ph += f->len ? 97400u : 24350u;   /* 1 Hz or 0.25 Hz */
        for (s = 0; s < 2; s++) {
            int32_t x = s ? *r : *l, y = x + ((f->pfb[s] * 1638) >> 12), i;
            for (i = 0; i < 4; i++) {    /* y[n] = a (x[n] - y[n-1]) + x[n-1] */
                int32_t o = ((a * (y - f->py[s][i])) >> 12) + f->px[s][i];
                f->px[s][i] = y;
                f->py[s][i] = o;
                y = o;
            }
            f->pfb[s] = y;
            x += (((y - x) >> 1) * fx_wet) >> 12;
            if (s)
                *r = x;
            else
                *l = x;
        }
        return;
    }
    if ((kind != FX_ECHO && kind != FX_REV) || fx_owner != k || !fx_mem)
        return;
    if (fx_clear) {
        uint32_t i;
        for (i = 0; i < FX_BUF; i++)
            fx_mem[i] = 0;
        memset(&fxs, 0, sizeof fxs);
        fx_clear = 0;
    }
    {
        uint32_t dec = kind == FX_ECHO ? 4u : 2u;
        int32_t o;
        fxs.acc += f->on ? (*l + *r) >> 1 : 0;
        if (++fxs.n >= dec) {
            int32_t x = fxs.acc / (int32_t)dec;
            fxs.acc = 0;
            fxs.n = 0;
            fxs.prev = fxs.cur;
            fxs.cur = kind == FX_ECHO ? fx_echo(x, f->len) : fx_rev(x, f->len);
        }
        o = fxs.prev + (fxs.cur - fxs.prev) * (int32_t)fxs.n / (int32_t)dec;
        o = (o * fx_wet) >> 12;
        *l += o;
        *r += o;
    }
}

/* the main loop's: deck k's effect on (its key down: kind, and its length or size or rate) or its input closed */
static int fx_press(int k, int kind, uint32_t len)
{
    fx_ch_t *f = &fxc[k];
    if ((kind == FX_ECHO || kind == FX_REV) && !fx_mem)
        return -1;
    if (kind == FX_ECHO || kind == FX_REV) {
        if (fx_owner != k || f->kind != kind) {
            if (fx_owner >= 0 && fx_owner != k && fxc[fx_owner].kind != FX_PHASER)
                fxc[fx_owner].kind = FX_OFF;
            fx_clear = 1;
        }
        fx_owner = (int8_t)k;
    } else if (fx_owner == k)
        fx_owner = -1;
    if (f->kind != kind)
        memset(f->px, 0, sizeof f->px), memset(f->py, 0, sizeof f->py), memset(f->pfb, 0, sizeof f->pfb);
    f->len = len;
    f->kind = (uint8_t)kind;
    f->on = 1;
    return 0;
}
static void fx_release(int k)
{
    fxc[k].on = 0;
    if (fxc[k].kind == FX_PHASER)
        fxc[k].kind = FX_OFF;            /* (the echo and the reverb: their tails on) */
}
static void fx_stop(int k)               /* the effect off at once, tail and all */
{
    fxc[k].on = 0;
    fxc[k].kind = FX_OFF;
    if (fx_owner == k)
        fx_owner = -1;
}
