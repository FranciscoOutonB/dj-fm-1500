/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The mixer (app.c includes this): two channels, one per deck, into the FM-1's output. Each has a 3-band EQ (HI, MID,
 * LOW: from killed to +6 dB), a filter (one knob: left a low-pass, right a high-pass, the middle none) and a fader;
 * a crossfader between them. The sound itself goes through audio.c's mx_out in the render; here the knobs, their
 * gains (tables: no maths library), the decks' on-air (what lighting follows: a channel heard is on air) and the
 * screen between the decks.
 *
 *   On the DECKS page, the deck in focus's channel: K1 HI, K2 MID, K3 LOW, K4 the filter, PRESET the fader; ALGO the
 *   crossfader */

#define MX_EQ_MAX 40                     /* 32: 0 dB */
#define MX_EQ_FLAT 32
#define MX_FADER_MAX 32
#define MX_XF 16                         /* the crossfader: -16 .. 16 */
#define MX_FILT 20                       /* the filter: -20 (low-pass) .. 20 (high-pass) */
enum { MX_HI, MX_MID, MX_LOW, MX_FILTER, MX_ROWS };

static const int16_t MX_EQ_Q12[MX_EQ_MAX + 1] = {   /* -26 dB .. 0 at 32 .. +6 dB; 0 killed */
    0, 225, 248, 272, 298, 328, 360, 395, 434, 476, 523, 574, 631, 693, 761, 835, 917, 1007, 1106, 1214, 1333,
    1464, 1607, 1765, 1938, 2128, 2337, 2566, 2817, 3094, 3397, 3730, 4096, 4465, 4868, 5307, 5786, 6308, 6876,
    7497, 8173};
static const int16_t MX_FADER_Q12[MX_FADER_MAX + 1] = {   /* squared */
    0, 4, 16, 36, 64, 100, 144, 196, 256, 324, 400, 484, 576, 676, 784, 900, 1024, 1156, 1296, 1444, 1600, 1764,
    1936, 2116, 2304, 2500, 2704, 2916, 3136, 3364, 3600, 3844, 4096};
static const int16_t MX_XF_Q12[2 * MX_XF + 1] = {   /* channel 1's gain across the crossfader (channel 2: mirrored) */
    4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4076,
    4017, 3920, 3784, 3612, 3406, 3166, 2896, 2598, 2276, 1931, 1567, 1189, 799, 401, 0};
static const int16_t MX_FF_Q12[2 * MX_FILT + 1] = {   /* 2 sin(pi fc / 44100): low-pass 7 kHz .. 60 Hz, high-pass
                                                        * 30 Hz .. 6 kHz */
    35, 44, 56, 71, 91, 115, 146, 185, 235, 298, 378, 480, 608, 771, 977, 1238, 1567, 1981, 2498, 3138, 0,
    23, 30, 39, 51, 66, 86, 112, 146, 190, 248, 323, 420, 548, 713, 929, 1209, 1572, 2040, 2639, 3396};
static const uint16_t MX_METER[16] = {   /* -48 .. -3 dB, 3 dB apart, 16-bit scale */
    130, 184, 260, 368, 519, 734, 1036, 1464, 2068, 2920, 4125, 5827, 8231, 11627, 16423, 23198};

static struct {
    int8_t eq[2][3];                     /* HI, MID, LOW: 0 .. MX_EQ_MAX */
    int8_t filt[2];
    int8_t fader[2];
    int8_t xf;
    uint8_t row;
    uint8_t meter[2];                    /* what the meters show (0 .. 16), falling slowly */
} mx = {{{MX_EQ_FLAT, MX_EQ_FLAT, MX_EQ_FLAT}, {MX_EQ_FLAT, MX_EQ_FLAT, MX_EQ_FLAT}}, {0, 0}, {MX_FADER_MAX, MX_FADER_MAX},
        0, MX_HI, {0, 0}};

/* the knobs into the render's gains, and each deck on air when its channel is heard */
static void mx_apply(void)
{
    int k, ch = 0;
    for (k = 0; k < AU_VOICES; k++) {
        mx_ch_t *c = &mxc[k];
        int32_t xg = MX_XF_Q12[k == 0 ? mx.xf + MX_XF : MX_XF - mx.xf];
        c->eq[0] = MX_EQ_Q12[mx.eq[k][MX_LOW]];
        c->eq[1] = MX_EQ_Q12[mx.eq[k][MX_MID]];
        c->eq[2] = MX_EQ_Q12[mx.eq[k][MX_HI]];
        c->ff = MX_FF_Q12[mx.filt[k] + MX_FILT];
        c->fmode = (int8_t)(mx.filt[k] < 0 ? -1 : mx.filt[k] > 0 ? 1 : 0);
        c->gain = (MX_FADER_Q12[mx.fader[k]] * xg) >> 12;
        if (k < dk.ndecks) {
            uint8_t on = c->gain > 0;
            if (dk.deck[k].on_air != on) {
                dk.deck[k].on_air = on;
                ch = 1;
            }
        }
    }
    if (ch)
        publish();
}

static void mx_frame(void)               /* (main loop: on air kept right as decks come and go) */
{
    static uint32_t gen;
    uint32_t g = (uint32_t)dk.ndecks ^ dk.deck[0].gen * 31u ^ dk.deck[1 % LK_DECKS].gen * 977u;
    if (g != gen) {
        gen = g;
        mx_apply();
    }
}

static void mx_xfade(int32_t e)
{
    if (!e)
        return;
    mx.xf = (int8_t)clamp(mx.xf + e, -MX_XF, MX_XF);
    mx_apply();
}

/* a knob turned by e: clamped, and held at mid (flat, or the filter off) for a detent as it passes it */
static int8_t mx_turn(int8_t v, int32_t e, int lo, int hi, int mid)
{
    int32_t n = clamp(v + e, lo, hi);
    if (v != mid && ((v < mid && n > mid) || (v > mid && n < mid)))
        n = mid;
    return (int8_t)n;
}

/* the knobs on channel ch (the deck in focus): HI, MID, LOW, the filter, the fader */
static void mx_knobs(int ch, int32_t hi, int32_t mid, int32_t low, int32_t filt, int32_t fader)
{
    if (!(hi || mid || low || filt || fader))
        return;
    if (hi)
        mx.eq[ch][MX_HI] = mx_turn(mx.eq[ch][MX_HI], hi, 0, MX_EQ_MAX, MX_EQ_FLAT);
    if (mid)
        mx.eq[ch][MX_MID] = mx_turn(mx.eq[ch][MX_MID], mid, 0, MX_EQ_MAX, MX_EQ_FLAT);
    if (low)
        mx.eq[ch][MX_LOW] = mx_turn(mx.eq[ch][MX_LOW], low, 0, MX_EQ_MAX, MX_EQ_FLAT);
    if (filt)
        mx.filt[ch] = mx_turn(mx.filt[ch], filt, -MX_FILT, MX_FILT, 0);
    if (fader)
        mx.fader[ch] = (int8_t)clamp(mx.fader[ch] + fader, 0, MX_FADER_MAX);
    mx_apply();
}

static int mx_level(int k)               /* channel k's meter, 0 .. 16 (what the render heard since last time) */
{
    int32_t p = mxc[k].peak;
    int n = 0;
    mxc[k].peak = 0;
    while (n < 16 && p >= MX_METER[n])
        n++;
    if (n < mx.meter[k])
        n = mx.meter[k] > 1 ? mx.meter[k] - 1 : 0;   /* (falls a step a frame) */
    mx.meter[k] = (uint8_t)n;
    return n;
}

static void mx_meter(int32_t x, int32_t y, int32_t w, int32_t h, int n)
{
    int i;
    int32_t sw = w / 16;
    for (i = 0; i < 16; i++)
        cv_rect(x + i * sw, y, sw - 1, h, i >= n ? C_LINE : i >= 15 ? C_RED : i >= 12 ? C_ORANGE : C_GREEN);
}

/* a knob as a bar, w wide at x, from its middle mark (EQ: 0 dB there, cut to the left, boost to the right; killed: all
 * red. The filter: low-pass to the left, high-pass to the right), in its channel's color */
static void mx_bar(int32_t x, int32_t y, int32_t w, int row, int v, uint16_t col)
{
    int32_t h = w / 2, p;
    cv_rect(x, y + 2, w, 1, C_LINE);
    if (row == MX_FILTER)
        p = h + h * v / MX_FILT;
    else if (v == 0) {
        cv_rect(x, y, w, 5, C_RED);
        return;
    } else
        p = v <= MX_EQ_FLAT ? h * v / MX_EQ_FLAT : h + h * (v - MX_EQ_FLAT) / (MX_EQ_MAX - MX_EQ_FLAT);
    if (p != h)
        cv_rect(x + (p < h ? p : h), y, p < h ? h - p : p - h, 5, col);
    cv_rect(x + h, y - 1, 1, 7, C_GRAY);
}

static void mx_label(int32_t y, const char *knob, const char *name)   /* "K1 HI" in the middle */
{
    int32_t lw = text_w(&FONT_XS, knob) + 4 + text_w(&FONT_XS, name);
    cv_text(120 - lw / 2, y, &FONT_XS, knob, C_HI);
    cv_text(120 - lw / 2 + text_w(&FONT_XS, knob) + 4, y, &FONT_XS, name, C_GRAY);
}

/* the beats of a deck's bar as 4 boxes at x (the one playing lit, the first purple), 0: none */
static void mx_beats(int32_t x, int i, int b)
{
    int k;
    for (k = 1; k <= 4; k++)
        cv_rect(x + (k - 1) * 10, 19, 8, 7, k == b ? (k == 1 ? C_PURPLE : deck_col(i, 1)) : C_LINE);
}

/* the mixer between the decks: 88 rows at y, two strips of 44. Each channel a column (1 blue on the left, 2 pink on the
 * right; the deck in focus bright): HI, MID, LOW (K1-K3), the filter (K4); its meter and fader (PRESET); the phase
 * meter (where each deck is in its bar, and how far apart their beats are: the dot in the middle and green, together);
 * the crossfader (ALGO) */
#define MX_W 84
#define MX_H 44
static void mx_draw(int32_t y)
{
    static const char *const ROW[MX_ROWS] = {"HI", "MID", "LOW", "FLT"};
    static const char *const KNOB[MX_ROWS] = {"K1", "K2", "K3", "K4"};
    int k, r, f = dk.focus - set.first, b[2] = {0, 0};
    double fr[2] = {0, 0};
    int32_t cx;
    cv_begin(240, MX_H, C_BLACK);        /* the EQ and the filter */
    for (r = 0; r < MX_ROWS; r++) {
        int32_t ry = 3 + r * 11;
        mx_label(ry - 3, KNOB[r], ROW[r]);
        for (k = 0; k < 2; k++)
            mx_bar(k ? 240 - 6 - MX_W : 6, ry, MX_W, r, r == MX_FILTER ? mx.filt[k] : mx.eq[k][r],
                   deck_col(k, k == f && k < dk.ndecks));
    }
    cv_blit(0, (uint32_t)y);
    cv_begin(240, MX_H, C_BLACK);        /* the meters, the faders, the phase, the crossfader */
    for (k = 0; k < 2; k++) {
        int32_t x = k ? 240 - 6 - MX_W : 6;
        mx_meter(x, 1, MX_W + 4, 4, mx_level(k));
        cv_rect(x, 8, MX_W, 5, C_LINE);
        cv_rect(x, 8, MX_W * mx.fader[k] / MX_FADER_MAX, 5, deck_col(k, k == f && k < dk.ndecks));
    }
    mx_label(4, "PRE", "VOL");
    for (k = 0; k < 2 && k < dk.ndecks; k++)
        if (dk.deck[k].rekordbox_id)
            b[k] = bar_beat(&dk.deck[k], deck_position(&dk.deck[k], now_s()), &fr[k]);
    mx_beats(6, 0, b[0]);
    mx_beats(240 - 6 - 38, 1, b[1]);
    cv_rect(56, 22, 128, 1, C_LINE);     /* the phase: deck 2's beat against deck 1's, half a beat each way */
    cv_rect(120, 18, 1, 9, C_GRAY);
    if (b[0] && b[1]) {
        double p = fr[1] - fr[0], ms;
        int on = dk.deck[0].playing && dk.deck[1].playing;
        if (p >= 0.5)
            p -= 1;
        if (p < -0.5)
            p += 1;
        ms = effective_bpm(&dk.deck[0], deck_position(&dk.deck[0], now_s()));
        ms = p * 60000 / (ms > 0 ? ms : 120);
        cx = 120 + (int32_t)(p * 128);
        cv_rect(cx - 2, 18, 5, 9, !on ? C_DIM : ms > -10 && ms < 10 ? C_GREEN : C_ORANGE);
    }
    cv_rect(40, 36, 160, 2, C_LINE);     /* the crossfader */
    cv_rect(120, 33, 1, 8, C_GRAY);
    cx = 120 + mx.xf * 80 / MX_XF;
    cv_rect(cx - 3, 31, 7, 12, C_WHITE);
    for (k = 0; k < 2; k++) {
        char t[2] = {(char)('1' + k), 0};
        cv_text(k ? 208 : 26, 31, &FONT_XS, t, k < dk.ndecks && dk.deck[k].on_air ? deck_col(k, 1) : C_DIM);
    }
    cv_blit(0, (uint32_t)(y + MX_H));
}
