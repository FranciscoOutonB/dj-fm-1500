/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The virtual players (deck.h): Foton's DJLinkSimulator in C. */
#include <stdlib.h>
#include <string.h>

/* a bigger block, the old bytes copied (the firmware's heap has no realloc) */
static void *grid_grow(void *p, uint32_t old_n, uint32_t new_n)
{
    void *q = malloc(new_n);
    if (q && p)
        memcpy(q, p, old_n);
    if (q)
        free(p);
    return q;
}
#include "deck.h"

/* ------------------------------------------------------------------ the grid */
int grid_begin(grid_build_t *b, grid_t *g, uint32_t hint)
{
    memset(g, 0, sizeof *g);
    b->g = g;
    b->cap = hint ? hint : 256u;
    b->cap_bc = 4;
    b->last_t = 0;
    b->bad = 0;
    g->d = (uint16_t *)malloc(b->cap * sizeof *g->d);
    g->bc_beat = (uint32_t *)malloc(b->cap_bc * sizeof *g->bc_beat);
    g->bc_bpm = (uint16_t *)malloc(b->cap_bc * sizeof *g->bc_bpm);
    if (!g->d || !g->bc_beat || !g->bc_bpm) {
        grid_free(g);
        b->bad = 1;
        return -1;
    }
    return 0;
}

void grid_add(grid_build_t *b, int bar, uint32_t bpm100, uint32_t t)
{
    grid_t *g = b->g;
    uint32_t gap;
    if (b->bad)
        return;
    if (g->n && (t < b->last_t || t - b->last_t > 8191u)) {
        b->bad = 1;                      /* out of order, or slower than 7.3 BPM: not a grid we keep */
        return;
    }
    if (g->n == b->cap) {
        uint16_t *d = (uint16_t *)grid_grow(g->d, b->cap * sizeof *d, (b->cap * 2u) * sizeof *d);
        if (!d) {
            b->bad = 1;
            return;
        }
        g->d = d;
        b->cap *= 2u;
    }
    if (!g->nbc || g->bc_bpm[g->nbc - 1u] != (uint16_t)bpm100) {
        if (g->nbc == b->cap_bc) {
            uint32_t *bb = (uint32_t *)grid_grow(g->bc_beat, b->cap_bc * sizeof *bb, b->cap_bc * 2u * sizeof *bb);
            uint16_t *bp = bb ? (uint16_t *)grid_grow(g->bc_bpm, b->cap_bc * sizeof *bp, b->cap_bc * 2u * sizeof *bp) : 0;
            if (bb)
                g->bc_beat = bb;
            if (!bp) {
                b->bad = 1;
                return;
            }
            g->bc_bpm = bp;
            b->cap_bc *= 2u;
        }
        g->bc_beat[g->nbc] = g->n;
        g->bc_bpm[g->nbc] = (uint16_t)bpm100;
        g->nbc++;
    }
    if (bar < 1)
        bar = 1;
    if (bar > 4)
        bar = 4;
    gap = g->n ? t - b->last_t : 0;
    if (!g->n)
        g->t0 = t;
    g->d[g->n++] = (uint16_t)(gap | (uint32_t)(bar - 1) << 13);
    b->last_t = t;
}

int grid_end(grid_build_t *b)
{
    grid_t *g = b->g;
    uint32_t i, k, t;
    if (b->bad) {
        grid_free(g);
        return -1;
    }
    g->chk = (uint32_t *)malloc(((g->n + GRID_CHK - 1u) / GRID_CHK + 1u) * sizeof *g->chk);
    if (!g->chk) {
        grid_free(g);
        return -1;
    }
    for (i = 0, k = 0, t = g->t0; i < g->n; i++) {
        if (i)
            t += g->d[i] & 0x1FFFu;
        if (i % GRID_CHK == 0)
            g->chk[k++] = t;
    }
    return 0;
}

void grid_free(grid_t *g)
{
    free(g->d);
    free(g->chk);
    free(g->bc_beat);
    free(g->bc_bpm);
    memset(g, 0, sizeof *g);
}

int grid_constant(grid_t *g, double bpm, int seconds)
{
    grid_build_t b;
    double beat_ms = 60000 / bpm;
    int64_t beats = djl_trunc((double)seconds * 1000 / beat_ms), i;
    uint32_t bpm100 = (uint32_t)djl_round(bpm * 100);
    if (grid_begin(&b, g, (uint32_t)(beats > 0 ? beats : 1)))
        return -1;
    for (i = 0; i < beats; i++)
        grid_add(&b, (int)(i % 4) + 1, bpm100, (uint32_t)djl_trunc((double)i * beat_ms));
    return grid_end(&b);
}

uint32_t grid_time(const grid_t *g, uint32_t i)
{
    uint32_t k = i / GRID_CHK, j, t;
    if (i >= g->n)
        return 0;
    t = g->chk[k];
    for (j = k * GRID_CHK + 1u; j <= i; j++)
        t += g->d[j] & 0x1FFFu;
    return t;
}

int grid_bar(const grid_t *g, uint32_t i) { return i < g->n ? (int)(g->d[i] >> 13 & 3u) + 1 : 0; }

double grid_bpm(const grid_t *g, uint32_t i)
{
    uint32_t lo = 0, hi = g->nbc;
    if (!g->nbc)
        return 0;
    while (hi - lo > 1u) {               /* the last change at or before beat i */
        uint32_t m = (lo + hi) / 2u;
        if (g->bc_beat[m] <= i)
            lo = m;
        else
            hi = m;
    }
    return (double)g->bc_bpm[lo] / 100;
}

int32_t grid_index_at(const grid_t *g, double ms)
{
    uint32_t nk, lo, hi, i, t, end;
    if (!g->n || (double)g->t0 > ms)
        return -1;
    nk = (g->n + GRID_CHK - 1u) / GRID_CHK;
    lo = 0;
    hi = nk;
    while (hi - lo > 1u) {
        uint32_t m = (lo + hi) / 2u;
        if ((double)g->chk[m] <= ms)
            lo = m;
        else
            hi = m;
    }
    i = lo * GRID_CHK;
    t = g->chk[lo];
    end = i + GRID_CHK < g->n ? i + GRID_CHK : g->n;
    while (i + 1u < end) {
        uint32_t nt = t + (g->d[i + 1u] & 0x1FFFu);
        if ((double)nt > ms)
            break;
        t = nt;
        i++;
    }
    return (int32_t)i;
}

/* ----------------------------------------------------------------- the decks */
void deck_init(deck_t *d, int number)
{
    memset(d, 0, sizeof *d);
    d->number = number;
    d->vinyl = 1;
}

double deck_position(const deck_t *d, double time)
{
    double ms, len;
    if (!d->playing)
        return d->position_ms;
    ms = d->position_ms + (time - d->since) * 1000 * (1 + d->pitch / 100) * (d->reverse ? -1.0 : 1.0);
    if (d->looping && d->has_loop && d->loop_end_ms > d->loop_start_ms) {
        double s = d->loop_start_ms, e = d->loop_end_ms;
        if (!d->reverse && d->position_ms < e && ms >= e)
            ms = s + djl_fmod(ms - s, e - s);
        else if (d->reverse && d->position_ms >= s && ms < s)
            ms = e - djl_fmod(s - ms, e - s);
    }
    len = (double)(d->track.dur_s * 1000);
    if (ms < 0)
        ms = 0;
    return ms < len ? ms : len;          /* min(max(ms, 0), len) */
}

static void re_anchor(deck_t *d, double time)
{
    d->position_ms = deck_position(d, time);
    d->since = time;
}

void deck_set_playing(deck_t *d, int playing, double time)
{
    re_anchor(d, time);
    d->playing = (uint8_t)(playing != 0);
    d->on_air = (uint8_t)(playing || d->on_air);
}

void deck_set_pitch(deck_t *d, double pitch, double time)
{
    re_anchor(d, time);
    d->pitch = pitch;
}

void deck_seek(deck_t *d, double ms, double time)
{
    d->position_ms = ms;
    d->since = time;
}

void deck_set_loop(deck_t *d, int has, double start_ms, double end_ms, int active, double time)
{
    re_anchor(d, time);
    d->has_loop = (uint8_t)(has != 0);
    d->loop_start_ms = start_ms;
    d->loop_end_ms = end_ms;
    d->looping = (uint8_t)(active && has);
}

void deck_set_reverse(deck_t *d, int reverse, double time)
{
    re_anchor(d, time);
    d->reverse = (uint8_t)(reverse != 0);
}

void deck_load(deck_t *d, const track_t *t, uint32_t id, double time, grid_t *old)
{
    if (old)
        *old = d->track.grid;
    d->track = *t;
    d->rekordbox_id = id;
    d->gen++;
    d->playing = 0;
    d->position_ms = 0;
    d->since = time;
    d->has_loop = 0;
    d->looping = 0;
    d->loop_in = 0;
}

int deck_play_state(const deck_t *d, double ms)
{
    double len = (double)(d->track.dur_s * 1000), c;
    if (len > 0 && ms >= len - 1)
        return 0x11;
    if (d->cue_playing)
        return 7;
    if (d->jog_held)
        return 3;
    if (d->playing)
        return d->looping ? 4 : 3;
    c = d->cue_point_ms - ms;
    if (d->has_cue_point && (c < 0 ? -c : c) < 30)
        return 6;
    return 5;
}

void deck_status(const deck_t *d, double time, const deck_shared_t *sh, djl_status_t *s)
{
    double ms = deck_position(d, time);
    const grid_t *g = &d->track.grid;
    int32_t bi = grid_index_at(g, ms);
    uint32_t i;
    djl_status_init(s);
    s->device = d->number;
    memcpy(s->name, DJL_NAME, sizeof DJL_NAME);
    s->track_player = d->number;
    s->track_slot = 3;                   /* USB */
    s->track_type = 1;                   /* rekordbox */
    s->rekordbox_id = d->rekordbox_id;
    s->play_state = deck_play_state(d, ms);
    s->playing = (uint8_t)(d->playing || d->jog_held);
    s->master = (uint8_t)(d->number == sh->master_deck);
    s->synced = d->synced;
    s->on_air = d->on_air;
    s->pitch = d->pitch;
    if (bi >= 0) {
        s->has_bpm = 1;
        s->bpm = grid_bpm(g, (uint32_t)bi);
    } else if (d->track.has_bpm) {
        s->has_bpm = 1;
        s->bpm = d->track.bpm;
    }
    if (g->n) {                          /* without a grid the player knows neither the beat nor the bar */
        s->has_beat = 1;
        s->beat = bi >= 0 ? bi + 1 : 0;
    }
    s->beat_in_bar = bi >= 0 ? grid_bar(g, (uint32_t)bi) : 0;
    if (s->has_beat) {                   /* the cue countdown: beats to the next memory point within 64 bars */
        for (i = 0; i < d->track.ncues; i++)
            if ((double)d->track.cues[i] > ms + 1)
                break;
        if (i < d->track.ncues) {
            int32_t cb = grid_index_at(g, (double)d->track.cues[i]);
            if (cb >= 0 && cb + 1 - s->beat <= 256) {
                s->has_cue = 1;
                s->beats_to_cue = cb + 1 - s->beat;
            }
        }
    }
    s->sync_number = sh->sync_number;
    s->handoff_to = d->number == sh->master_deck ? sh->handoff_to : -1;
    s->bpm_only = d->bpm_only;
    s->has_fader = d->has_fader;
    s->fader_pitch = d->fader_pitch;
    s->reverse = d->reverse;
    s->vinyl = d->vinyl;
    s->slipping = (uint8_t)(d->slip && d->looping);
    s->jog_held = d->jog_held;
    s->master_tempo = d->master_tempo;
    if (d->track.has_key) {
        s->has_key = 1;
        djl_key_bytes(djl_key_at_tempo(d->track.key, d->pitch, d->master_tempo), s->key);
    }
    s->key_shift_cents = (int32_t)(d->key_shift * 100);   /* (32-bit: no 64-bit multiply beside loads, CPU.md) */
    if (d->looping && d->has_loop) {
        double beat_ms = s->has_bpm ? 60000 / s->bpm : 0;
        s->has_loop = 1;
        s->loop_start_ms = (int32_t)djl_trunc(d->loop_start_ms);
        s->loop_end_ms = (int32_t)djl_trunc(d->loop_end_ms);
        s->loop_beats = beat_ms > 0 ? (int)djl_trunc((d->loop_end_ms - d->loop_start_ms) / beat_ms + 0.02) : 0;
    }
}

void deck_position_pkt(const deck_t *d, double time, djl_position_t *p)
{
    double ms = deck_position(d, time);
    int32_t bi = grid_index_at(&d->track.grid, ms);
    p->device = d->number;
    p->track_len_s = d->track.dur_s;
    p->position_ms = (int)djl_trunc(ms);
    p->pitch = d->pitch;
    p->has_bpm = bi >= 0 || d->track.has_bpm;
    p->eff_bpm = p->has_bpm ? (bi >= 0 ? grid_bpm(&d->track.grid, (uint32_t)bi) : d->track.bpm) * (1 + d->pitch / 100)
                            : 0;
}

int deck_beat(const deck_t *d, double time, int *last_beat, djl_beat_t *b)
{
    const grid_t *g = &d->track.grid;
    double ms, next;
    int32_t bi;
    if (!d->playing || !g->n)
        return 0;
    ms = deck_position(d, time);
    bi = grid_index_at(g, ms);
    if (bi < 0 || bi + 1 == *last_beat)
        return 0;
    *last_beat = bi + 1;
    next = (uint32_t)bi + 1u < g->n ? (double)grid_time(g, (uint32_t)bi + 1u) - ms : 0;
    b->device = d->number;
    b->bpm = grid_bpm(g, (uint32_t)bi);
    b->pitch = d->pitch;
    b->beat_in_bar = grid_bar(g, (uint32_t)bi);
    b->next_beat_ms = (int)djl_trunc(next / (1 + d->pitch / 100));
    return 1;
}
