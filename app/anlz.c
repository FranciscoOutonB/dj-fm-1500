/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* rekordbox's ANLZ0000.DAT (anlz.h): the beat grid, the memory points and the preview waveform, as Foton's RekordboxANLZ.swift reads them. */
#include <string.h>
#include "anlz.h"

static uint32_t be(const uint8_t *b, int n)
{
    uint32_t v = 0;
    int i;
    for (i = 0; i < n; i++)
        v = v << 8 | b[i];
    return v;
}

static int rd(anlz_read_fn read, void *ctx, uint32_t off, uint8_t *b, uint32_t n)
{
    return read(ctx, off, b, n) == (int)n ? 0 : -1;
}

static void add_cue(track_t *t, uint32_t ms)
{
    uint32_t k;
    if (t->ncues >= TRACK_CUES)
        return;
    k = t->ncues++;
    while (k > 0 && t->cues[k - 1] > ms) {   /* by position */
        t->cues[k] = t->cues[k - 1];
        k--;
    }
    t->cues[k] = ms;
}

static int grid_section(anlz_read_fn read, void *ctx, uint32_t s, uint32_t len, track_t *t)
{
    static uint8_t buf[512];
    uint8_t h[24];
    grid_build_t gb;
    uint32_t hl, count, i, o;
    if (rd(read, ctx, s, h, 24))
        return -1;
    hl = be(h + 4, 4);
    count = be(h + 20, 4);
    if (hl + count * 8u > len)
        count = len > hl ? (len - hl) / 8u : 0;   /* (Foton drops the entries past the section's end) */
    if (grid_begin(&gb, &t->grid, count ? count : 1u))
        return -1;
    for (i = 0; i < count; i += 64u) {
        uint32_t k, m = count - i < 64u ? count - i : 64u;
        o = s + hl + i * 8u;
        if (rd(read, ctx, o, buf, m * 8u))
            break;
        for (k = 0; k < m; k++)
            grid_add(&gb, (int)be(buf + k * 8u, 2), be(buf + k * 8u + 2u, 2), be(buf + k * 8u + 4u, 4));
    }
    return grid_end(&gb);
}

static void cue_section(anlz_read_fn read, void *ctx, uint32_t s, uint32_t len, track_t *t)
{
    uint8_t h[20], e[40];
    uint32_t hl, count, i, o, hot;
    if (rd(read, ctx, s, h, 20))
        return;
    hl = be(h + 4, 4);
    hot = be(h + 12, 4) == 1u;           /* the hot cues' list: A..H kept (t->hot) */
    count = be(h + 18, 2);
    for (i = 0, o = s + hl; i < count && o + 40u <= s + len; i++) {
        uint32_t l, ms;
        if (rd(read, ctx, o, e, 40) || memcmp(e, "PCPT", 4))
            break;
        l = be(e + 8, 4);
        ms = be(e + 32, 4);
        if (hot) {
            uint32_t n = be(e + 12, 4);
            if (ms != 0xFFFFFFFFu && n >= 1u && n <= 8u) {
                t->hot[n - 1u] = ms;
                t->hot_set |= (uint8_t)(1u << (n - 1u));
            }
        } else if (ms != 0xFFFFFFFFu && be(e + 12, 4) == 0u)
            add_cue(t, ms);
        if (!l)
            break;
        o += l;
    }
}

int anlz_load(anlz_read_fn read, void *ctx, uint32_t size, track_t *t)
{
    uint8_t h[12];
    uint32_t o;
    int got_grid = 0;
    if (rd(read, ctx, 0, h, 12) || memcmp(h, "PMAI", 4))
        return -1;
    o = be(h + 4, 4);
    memset(&t->grid, 0, sizeof t->grid);
    t->ncues = 0;
    t->hot_set = 0;
    while (o + 12u <= size) {
        uint32_t len;
        if (rd(read, ctx, o, h, 12))
            break;
        len = be(h + 8, 4);
        if (len < 12u || (size != 0xFFFFFFFFu && o + len > size))
            break;
        if (!memcmp(h, "PQTZ", 4) && !got_grid) {
            if (grid_section(read, ctx, o, len, t))
                return -1;
            got_grid = 1;
        } else if (!memcmp(h, "PCOB", 4))
            cue_section(read, ctx, o, len, t);
        o += len;
    }
    return 0;
}

uint32_t anlz_preview(anlz_read_fn read, void *ctx, uint32_t size, uint8_t *out)
{
    uint8_t h[16];
    uint32_t o, i;
    if (rd(read, ctx, 0, h, 12) || memcmp(h, "PMAI", 4))
        return 0;
    o = be(h + 4, 4);
    while (o + 16u <= size) {
        uint32_t hl, len, n;
        if (rd(read, ctx, o, h, 16))
            break;
        hl = be(h + 4, 4);
        len = be(h + 8, 4);
        if (len < 12u || (size != 0xFFFFFFFFu && o + len > size))
            break;
        if (!memcmp(h, "PWAV", 4)) {     /* (Foton: header length, then be(12) bytes, all inside the section) */
            n = be(h + 12, 4);
            if (hl + n > len || n > ANLZ_WAVE || rd(read, ctx, o + hl, out, n))
                return 0;
            for (i = 0; i < n; i++)
                out[i] &= 0x1Fu;
            return n;
        }
        o += len;
    }
    return 0;
}

void anlz_sections(anlz_read_fn read, void *ctx, uint32_t size, const char *tags, int n, uint32_t *off, uint32_t *len,
                   uint32_t *hl)
{
    uint8_t h[12];
    uint32_t o;
    int i;
    for (i = 0; i < n; i++)
        off[i] = len[i] = hl[i] = 0;
    if (rd(read, ctx, 0, h, 12) || memcmp(h, "PMAI", 4))
        return;
    o = be(h + 4, 4);
    while (o + 12u <= size) {
        uint32_t l;
        if (rd(read, ctx, o, h, 12))
            break;
        l = be(h + 8, 4);
        if (l < 12u || o + l > size)
            break;
        for (i = 0; i < n; i++)
            if (!memcmp(h, tags + 4 * i, 4) && !len[i] && be(h + 4, 4) <= l) {
                off[i] = o, len[i] = l, hl[i] = be(h + 4, 4);
                break;
            }
        o += l;
    }
}
