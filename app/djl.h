/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* Pro DJ Link packets in C: the layouts of Foton's Sources/FotonCore/DJLinkEncode.swift, DJLink.swift (the parser) and
 * DJLinkControl.swift (key bytes, sync and master commands), byte for byte (tests/parity checks it against Foton).
 * Multi-byte numbers big-endian. No platform calls: the firmware, the host simulator and the tests share it.
 *
 * The protocol is implemented for interoperability, from public reverse-engineering notes (dysentery, Beat Link). The
 * players announce themselves as "DJ-FM 1500", never as a Pioneer model (LEGAL.md). */
#pragma once
#include <stdint.h>

#define DJL_PORT_ANNOUNCE 50000u
#define DJL_PORT_BEAT 50001u
#define DJL_PORT_STATUS 50002u
#define DJL_NAME "DJ-FM 1500"
#define DJL_MIXER_DEVICE 33

#define DJL_KEEPALIVE_LEN 0x36u
#define DJL_BEAT_LEN 0x60u
#define DJL_POSITION_LEN 0x3Cu
#define DJL_STATUS_LEN 0x200u
#define DJL_MAX_LEN 0x200u

typedef struct {
    int device;
    double bpm;                 /* track BPM, without pitch */
    double pitch;               /* percent */
    int beat_in_bar;
    int next_beat_ms;
} djl_beat_t;

typedef struct {
    int device;
    int track_len_s;
    int position_ms;
    double pitch;               /* percent */
    int has_bpm;
    double eff_bpm;             /* with pitch */
} djl_position_t;

/* player status (port 50002, type 0x0A). has_* = 0: Swift's nil */
typedef struct {
    int device;
    char name[21];
    int track_player, track_slot, track_type;
    uint32_t rekordbox_id;
    int play_state;
    uint8_t playing, master, synced, on_air;
    double pitch;
    uint8_t has_bpm;
    double bpm;                 /* without pitch */
    uint8_t has_beat;
    int32_t beat;               /* from 1 */
    int beat_in_bar;
    uint8_t has_cue;
    int beats_to_cue;
    int sync_number;
    int handoff_to;             /* -1 none */
    uint8_t bpm_only, has_fader;
    double fader_pitch;
    uint8_t reverse, vinyl, slipping, jog_held, master_tempo;
    uint8_t has_key;
    uint8_t key[3];
    int64_t key_shift_cents;
    uint8_t has_loop;
    int32_t loop_start_ms, loop_end_ms;
    int loop_beats;
} djl_status_t;

void djl_status_init(djl_status_t *s);   /* the defaults a plain deck sends (vinyl on, nothing set) */

/* each writes the datagram into out (DJL_MAX_LEN bytes) and returns its length */
uint32_t djl_keepalive(uint8_t *out, const char *name, int device, const uint8_t mac[6], const uint8_t ip[4],
                       int device_type);
uint32_t djl_enc_beat(uint8_t *out, const djl_beat_t *b, const char *name);
uint32_t djl_enc_position(uint8_t *out, const djl_position_t *p, const char *name);
uint32_t djl_enc_status(uint8_t *out, const djl_status_t *s, const char *name);
/* control packets on 50001 (DJLinkControl): 0x2A sync on / off / become master, 0x26 handoff request, 0x27 answer */
enum { DJL_SYNC_ON, DJL_SYNC_OFF, DJL_BECOME_MASTER, DJL_HANDOFF_REQUEST, DJL_HANDOFF_RESPONSE };
uint32_t djl_enc_control(uint8_t *out, int kind, int from, int yielded, const char *name);

/* parsing: what came in, from any of the three ports */
enum { DJL_NONE, DJL_ANNOUNCE, DJL_BEAT, DJL_POSITION, DJL_STATUS, DJL_CONTROL };
typedef struct {
    int kind;
    union {
        struct {
            char name[21];
            int number;
            uint8_t ip[4];
        } ann;
        djl_beat_t beat;
        djl_position_t pos;
        djl_status_t st;
        struct {
            int what;           /* DJL_SYNC_ON .. DJL_HANDOFF_RESPONSE */
            int from;
            int yielded;
        } ctl;
    } u;
} djl_packet_t;
int djl_parse(const uint8_t *b, uint32_t n, djl_packet_t *p);   /* the kind; DJL_NONE: not a packet we know */

/* keys (DJKey): the three bytes at 0x15C from a name ("Am", "F#m", "Db", "8A", "12B"), the key at a tempo */
typedef struct {
    int tonic;                  /* 0 = C .. 11 = B */
    uint8_t major, off_key;
} djl_key_t;
int djl_key_parse(const char *name, djl_key_t *k);   /* 1 = a key */
djl_key_t djl_key_at_tempo(djl_key_t k, double pitch, int master_tempo);
void djl_key_bytes(djl_key_t k, uint8_t out[3]);
const char *djl_key_name(djl_key_t k, char out[8]);  /* "F#m", "Db" (ASCII accidentals) */

/* Swift's x.rounded() (half away from zero) and Int(x) (toward zero), without libm */
int64_t djl_round(double x);
static inline int64_t djl_trunc(double x) { return (int64_t)x; }
double djl_log2(double x);
double djl_fmod(double x, double y);   /* truncatingRemainder */
