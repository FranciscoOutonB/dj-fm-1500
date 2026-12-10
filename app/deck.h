/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The virtual players: Foton's DJLinkSimulator (Sources/FotonCore/TimeEngine.swift) in C. A deck's playhead, the
 * status, precise position and beat packets it sends, from a track's beat grid. Times in seconds (double), positions
 * in ms (double), as Foton does, so the packets come out the same byte for byte (tests/parity).
 *
 * The beat grid is kept small: 2 bytes a beat (the gap to the beat before, 13 bits, and the beat in the bar, 2 bits),
 * the tempo changes apart, and the time of every 64th beat to find a beat quickly. A one-hour mix at 128 BPM is 15 KB. */
#pragma once
#include <stdint.h>
#include "djl.h"

#define GRID_CHK 64u                     /* a checkpoint every 64 beats */
typedef struct {
    uint32_t n;                          /* beats */
    uint32_t t0;                         /* the first beat's time, ms */
    uint16_t *d;                         /* per beat: gap to the beat before (ms, 13 bits; beat 0: 0) | (in bar - 1) << 13 */
    uint32_t *chk;                       /* the time of beat k * GRID_CHK */
    uint32_t *bc_beat;                   /* tempo changes: from this beat on, bc_bpm (BPM x 100) */
    uint16_t *bc_bpm;
    uint32_t nbc;
} grid_t;

/* building one: grid_begin, grid_add for each beat in order, grid_end. 0 = done, -1 = no memory / out of order */
typedef struct {
    grid_t *g;
    uint32_t cap, cap_bc, last_t;
    int bad;
} grid_build_t;
int grid_begin(grid_build_t *b, grid_t *g, uint32_t beats_hint);
void grid_add(grid_build_t *b, int beat_in_bar, uint32_t bpm100, uint32_t time_ms);
int grid_end(grid_build_t *b);
void grid_free(grid_t *g);
/* Foton's DJLinkSimulator.makeTrack grid: beats at Int(i * 60000 / bpm), in bar i % 4 + 1, for `seconds` */
int grid_constant(grid_t *g, double bpm, int seconds);
uint32_t grid_time(const grid_t *g, uint32_t i);
int grid_bar(const grid_t *g, uint32_t i);             /* beat in bar, 1..4 */
double grid_bpm(const grid_t *g, uint32_t i);
int32_t grid_index_at(const grid_t *g, double ms);    /* the last beat at or before ms; -1 none */

#define TRACK_TITLE 48
#define TRACK_CUES 16
typedef struct {
    char title[TRACK_TITLE];             /* UTF-8, as the database has it */
    char artist[TRACK_TITLE];
    int dur_s;
    uint8_t has_bpm, has_key;
    double bpm;                          /* the database's, without pitch */
    djl_key_t key;
    grid_t grid;
    uint32_t cues[TRACK_CUES];           /* memory points (not hot cues), ms, sorted */
    uint8_t ncues;
    uint32_t hot[8];                     /* hot cues 1..8 (rekordbox's A..H, or set here), ms; hot_set: which are */
    uint8_t hot_set;
} track_t;

typedef struct {
    int number;
    uint32_t rekordbox_id;               /* 0: no track */
    track_t track;
    uint32_t gen;                        /* a new number at each load (the beats counted again) */
    uint8_t playing, on_air;
    double position_ms;                  /* the playhead when `since` was set */
    double since;                        /* seconds */
    double pitch;                        /* percent */
    uint8_t has_loop, looping;
    uint8_t loop_in;                     /* LOOP IN pressed, OUT not yet: the in-point waits in loop_start_ms */
    uint8_t pitch_range;                 /* the app's: 0 +-6 %, 1 +-10 %, 2 +-16 %, 3 WIDE (+-100 %) */
    double loop_start_ms, loop_end_ms;
    uint8_t has_cue_point;
    double cue_point_ms;
    uint8_t reverse, synced, bpm_only, vinyl, slip, master_tempo, jog_held, cue_playing, has_fader;
    int key_shift;                       /* semitones */
    double fader_pitch;
} deck_t;

void deck_init(deck_t *d, int number);
double deck_position(const deck_t *d, double time);
void deck_set_playing(deck_t *d, int playing, double time);
void deck_set_pitch(deck_t *d, double pitch, double time);
void deck_seek(deck_t *d, double ms, double time);
void deck_set_loop(deck_t *d, int has, double start_ms, double end_ms, int active, double time);
void deck_set_reverse(deck_t *d, int reverse, double time);
/* the track moves in (its grid with it; the deck's old one is handed back in `old` to free later): stopped at 0 */
void deck_load(deck_t *d, const track_t *t, uint32_t rekordbox_id, double time, grid_t *old);
int deck_play_state(const deck_t *d, double ms);

/* what Foton's simulator shares among its decks: its master, the handoff, Sync_n */
typedef struct {
    int master_deck;                     /* 0: none of ours */
    int handoff_to;                      /* -1 */
    int sync_number;
} deck_shared_t;

void deck_status(const deck_t *d, double time, const deck_shared_t *sh, djl_status_t *s);
void deck_position_pkt(const deck_t *d, double time, djl_position_t *p);
/* a beat packet when a new beat has started since *last_beat (DJLinkSimulator.packets): 1 = b filled */
int deck_beat(const deck_t *d, double time, int *last_beat, djl_beat_t *b);
