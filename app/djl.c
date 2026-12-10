/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* Pro DJ Link packets (djl.h): Foton's DJLinkEncode.swift, DJLink.swift's parser and DJLinkControl.swift in C. */
#include "djl.h"

static const uint8_t MAGIC[10] = {'Q', 's', 'p', 't', '1', 'W', 'm', 'J', 'O', 'L'};

int64_t djl_round(double x)
{
    int64_t t = (int64_t)x;
    double f = x - (double)t;            /* exact for doubles */
    if (f >= 0.5)
        t++;
    else if (f <= -0.5)
        t--;
    return t;
}

double djl_fmod(double x, double y)
{
    double q;
    if (y == 0)
        return 0;
    q = (double)(int64_t)(x / y);
    return x - q * y;
}

/* log2 for the key's semitones (1 + pitch / 100: 0 .. 2): ln by atanh's series after taking out powers of two */
double djl_log2(double x)
{
    double e = 0, z, z2, t, s;
    int k;
    if (x <= 0)
        return -1e300;
    while (x > 1.4142135623730951) {
        x *= 0.5;
        e += 1;
    }
    while (x < 0.7071067811865476) {
        x *= 2;
        e -= 1;
    }
    z = (x - 1) / (x + 1);
    z2 = z * z;
    t = z;
    s = 0;
    for (k = 1; k < 60; k += 2) {
        s += t / k;
        t *= z2;
    }
    return e + 2 * s * 1.4426950408889634;
}

static void put(uint8_t *b, uint32_t off, int64_t v, int size)
{
    int i;
    for (i = 0; i < size; i++)
        b[off + (uint32_t)i] = (uint8_t)(v >> (8 * (size - 1 - i)));
}

static int64_t get(const uint8_t *b, uint32_t n, uint32_t off, int size)
{
    int64_t v = 0;
    int i;
    if (off + (uint32_t)size > n)
        return 0;
    for (i = 0; i < size; i++)
        v = v << 8 | b[off + (uint32_t)i];
    return v;
}

static uint32_t name_len(const char *s)
{
    uint32_t n = 0;
    while (s && s[n] && n < 20u)
        n++;
    return n;
}

static void header(uint8_t *b, uint8_t type, const char *name, uint32_t len)
{
    uint32_t i, n = name_len(name);
    for (i = 0; i < len; i++)
        b[i] = 0;
    for (i = 0; i < 10u; i++)
        b[i] = MAGIC[i];
    b[0x0A] = type;
    for (i = 0; i < n; i++)
        b[0x0B + i] = (uint8_t)name[i];
}

static int64_t pitch_raw(double percent) { return djl_round((percent / 100 + 1) * (double)0x100000); }
static double pitch_percent(int64_t raw) { return ((double)raw / (double)0x100000 - 1) * 100; }

void djl_status_init(djl_status_t *s)
{
    uint8_t *p = (uint8_t *)s;
    uint32_t i;
    for (i = 0; i < sizeof *s; i++)
        p[i] = 0;
    s->vinyl = 1;
    s->handoff_to = -1;
}

uint32_t djl_keepalive(uint8_t *p, const char *name, int device, const uint8_t mac[6], const uint8_t ip[4],
                       int device_type)
{
    static const uint8_t TAIL[6] = {0x02, 0x00, 0x00, 0x00, 0x01, 0x64};
    uint32_t i, n = name_len(name);
    for (i = 0; i < 10u; i++)
        p[i] = MAGIC[i];
    p[0x0A] = 0x06;
    p[0x0B] = 0x00;
    for (i = 0; i < 20u; i++)
        p[0x0C + i] = i < n ? (uint8_t)name[i] : 0;
    p[0x20] = 0x01;
    p[0x21] = 0x02;
    p[0x22] = 0x00;
    p[0x23] = 0x36;
    p[0x24] = (uint8_t)device;
    p[0x25] = (uint8_t)device_type;
    for (i = 0; i < 6u; i++)
        p[0x26 + i] = mac ? mac[i] : 0;
    for (i = 0; i < 4u; i++)
        p[0x2C + i] = ip ? ip[i] : 0;
    for (i = 0; i < 6u; i++)
        p[0x30 + i] = TAIL[i];
    return DJL_KEEPALIVE_LEN;
}

uint32_t djl_enc_beat(uint8_t *b, const djl_beat_t *beat, const char *name)
{
    double eff = beat->bpm * (1 + beat->pitch / 100);
    double beat_ms = beat->bpm > 0 ? 60000 / eff : 500;
    double next = (double)beat->next_beat_ms;
    double to_bar = (double)(4 - beat->beat_in_bar) * beat_ms + next;
    double t[6];
    uint32_t i;
    header(b, 0x28, name, DJL_BEAT_LEN);
    b[0x1F] = 0x01;
    b[0x21] = (uint8_t)beat->device;
    put(b, 0x22, 0x3C, 2);
    t[0] = next;                         /* next beat, 2nd beat, next bar, 4th beat, 2nd bar, 8th beat */
    t[1] = next + beat_ms;
    t[2] = to_bar;
    t[3] = next + 3 * beat_ms;
    t[4] = to_bar + 4 * beat_ms;
    t[5] = next + 7 * beat_ms;
    for (i = 0; i < 6u; i++)
        put(b, 0x24 + i * 4u, djl_trunc(t[i]), 4);
    for (i = 0x3C; i < 0x54u; i++)
        b[i] = 0xFF;
    put(b, 0x54, pitch_raw(beat->pitch), 4);
    put(b, 0x5A, djl_round(beat->bpm * 100), 2);
    b[0x5C] = (uint8_t)beat->beat_in_bar;
    b[0x5F] = (uint8_t)beat->device;
    return DJL_BEAT_LEN;
}

uint32_t djl_enc_position(uint8_t *b, const djl_position_t *p, const char *name)
{
    header(b, 0x0B, name, DJL_POSITION_LEN);
    b[0x1F] = 0x02;
    b[0x21] = (uint8_t)p->device;
    put(b, 0x22, 0x18, 2);
    put(b, 0x24, p->track_len_s, 4);
    put(b, 0x28, p->position_ms, 4);
    put(b, 0x2C, djl_round(p->pitch * 100), 4);
    put(b, 0x38, p->has_bpm ? djl_round(p->eff_bpm * 10) : (int64_t)0xFFFFFFFF, 4);
    return DJL_POSITION_LEN;
}

uint32_t djl_enc_status(uint8_t *b, const djl_status_t *s, const char *name)
{
    int has_track = s->track_type != 0 && s->rekordbox_id != 0;
    int moving = s->playing && !s->jog_held;
    int64_t pitch = pitch_raw(s->pitch);
    int64_t fader = moving ? pitch_raw(s->has_fader ? s->fader_pitch : s->pitch) : 0;
    header(b, 0x0A, name && name[0] ? name : s->name, DJL_STATUS_LEN);
    b[0x1F] = 0x01;
    b[0x20] = 0x06;
    b[0x21] = (uint8_t)s->device;
    put(b, 0x22, 0x200 - 0x24, 2);
    b[0x24] = (uint8_t)s->device;
    b[0x27] = has_track ? 1 : 0;
    b[0x28] = (uint8_t)s->track_player;
    b[0x29] = (uint8_t)s->track_slot;
    b[0x2A] = (uint8_t)s->track_type;
    put(b, 0x2C, s->rekordbox_id, 4);
    b[0x7B] = (uint8_t)s->play_state;
    put(b, 0x84, s->sync_number, 4);
    b[0x89] = (uint8_t)(0x84 | (s->playing ? 0x40 : 0) | (s->master ? 0x20 : 0) | (s->synced ? 0x10 : 0) |
                        (s->on_air ? 0x08 : 0) | (s->synced && s->bpm_only ? 0x02 : 0));
    b[0x8B] = moving ? 0xFA : 0xFE;      /* P2: moving / stopped */
    put(b, 0x8C, pitch, 4);
    put(b, 0x98, fader, 4);
    put(b, 0xC0, pitch, 4);
    put(b, 0xC4, fader, 4);
    put(b, 0x90, !has_track ? 0x7FFF : !s->has_bpm ? 0 : 0x8000, 2);
    put(b, 0x92, s->has_bpm ? djl_round(s->bpm * 100) : 0xFFFF, 2);
    b[0x9D] = !has_track ? 0 : !s->playing || s->reverse ? 0x01 : s->slipping ? 0x0B : s->vinyl ? 0x09 : 0x0D;
    b[0x9E] = !s->master ? 0 : s->has_bpm && s->has_beat ? 1 : 2;
    b[0x9F] = s->handoff_to >= 0 ? (uint8_t)s->handoff_to : 0xFF;
    put(b, 0xA0, s->has_beat ? (int64_t)s->beat : (int64_t)0xFFFFFFFF, 4);
    put(b, 0xA4, s->has_cue ? s->beats_to_cue : 0x01FF, 2);
    b[0xA6] = (uint8_t)s->beat_in_bar;
    b[0xCC] = 0x1F;                      /* the newest players' layout (status block size), as Foton sends it */
    b[0x158] = s->master_tempo ? 1 : 0;
    if (s->has_key) {
        b[0x15C] = s->key[0];
        b[0x15D] = s->key[1];
        b[0x15E] = s->key[2];
    }
    put(b, 0x164, s->key_shift_cents, 8);
    if (s->has_loop) {
        int64_t e = djl_round((double)s->loop_end_ms * 1000 / 65536);
        put(b, 0x1B6, djl_round((double)s->loop_start_ms * 1000 / 65536), 4);
        put(b, 0x1BE, e < 1 ? 1 : e, 4);
        put(b, 0x1C8, s->loop_beats, 2);
    }
    return DJL_STATUS_LEN;
}

uint32_t djl_enc_control(uint8_t *b, int kind, int from, int yielded, const char *name)
{
    int value = kind == DJL_SYNC_ON ? 0x10 : kind == DJL_SYNC_OFF ? 0x20 : kind == DJL_BECOME_MASTER ? 0x01
              : kind == DJL_HANDOFF_RESPONSE ? (yielded ? 1 : 0) : -1;
    uint8_t type = kind == DJL_HANDOFF_REQUEST ? 0x26 : kind == DJL_HANDOFF_RESPONSE ? 0x27 : 0x2A;
    uint32_t len = value < 0 ? 0x28u : 0x2Cu;
    header(b, type, name, len);
    b[0x1F] = 0x01;
    b[0x21] = (uint8_t)from;
    put(b, 0x22, value < 0 ? 4 : 8, 2);
    b[0x27] = (uint8_t)from;
    if (value >= 0)
        b[0x2B] = (uint8_t)value;
    return len;
}

/* ------------------------------------------------------------------ parsing */
static void get_name(const uint8_t *b, uint32_t n, uint32_t off, char out[21])
{
    uint32_t i, k = 0, a, z;
    out[0] = 0;
    if (off + 20u > n)
        return;
    for (z = 0; z < 20u && b[off + z]; z++)
        ;
    for (a = 0; a < z && (b[off + a] == ' ' || b[off + a] == '\t'); a++)
        ;
    while (z > a && (b[off + z - 1u] == ' ' || b[off + z - 1u] == '\t'))
        z--;
    for (i = a; i < z; i++)
        out[k++] = (char)b[off + i];
    out[k] = 0;
}

int djl_parse(const uint8_t *b, uint32_t n, djl_packet_t *p)
{
    uint32_t i;
    p->kind = DJL_NONE;
    if (n <= 0x0Au)
        return DJL_NONE;
    for (i = 0; i < 10u; i++)
        if (b[i] != MAGIC[i])
            return DJL_NONE;
    switch (b[0x0A]) {
    case 0x06:
        if (n < 0x30u)
            return DJL_NONE;
        get_name(b, n, 0x0C, p->u.ann.name);
        p->u.ann.number = b[0x24];
        for (i = 0; i < 4u; i++)
            p->u.ann.ip[i] = b[0x2C + i];
        return p->kind = DJL_ANNOUNCE;
    case 0x28:
        if (n < 0x60u)
            return DJL_NONE;
        p->u.beat.device = b[0x21];
        p->u.beat.bpm = (double)get(b, n, 0x5A, 2) / 100;
        p->u.beat.pitch = pitch_percent(get(b, n, 0x54, 4));
        p->u.beat.beat_in_bar = b[0x5C];
        p->u.beat.next_beat_ms = (int)get(b, n, 0x24, 4);
        return p->kind = DJL_BEAT;
    case 0x0B: {
        int64_t pitch, bpm;
        if (n < 0x3Cu)
            return DJL_NONE;
        pitch = get(b, n, 0x2C, 4);
        if (pitch >= 0x80000000LL)
            pitch -= 0x100000000LL;
        bpm = get(b, n, 0x38, 4);
        p->u.pos.device = b[0x21];
        p->u.pos.track_len_s = (int)get(b, n, 0x24, 4);
        p->u.pos.position_ms = (int)get(b, n, 0x28, 4);
        p->u.pos.pitch = (double)pitch / 100;
        p->u.pos.has_bpm = bpm != 0xFFFFFFFFLL;
        p->u.pos.eff_bpm = p->u.pos.has_bpm ? (double)bpm / 10 : 0;
        return p->kind = DJL_POSITION;
    }
    case 0x0A: {
        djl_status_t *s = &p->u.st;
        uint8_t flags, p3;
        int64_t bpm, beat, cue;
        if (n < 0xD0u)
            return DJL_NONE;
        djl_status_init(s);
        flags = b[0x89];
        bpm = get(b, n, 0x92, 2);
        beat = get(b, n, 0xA0, 4);
        cue = get(b, n, 0xA4, 2);
        s->device = b[0x21];
        get_name(b, n, 0x0B, s->name);
        s->track_player = b[0x28];
        s->track_slot = b[0x29];
        s->track_type = b[0x2A];
        s->rekordbox_id = (uint32_t)get(b, n, 0x2C, 4);
        s->play_state = b[0x7B];
        s->playing = (flags & 0x40) != 0;
        s->master = (flags & 0x20) != 0;
        s->synced = (flags & 0x10) != 0;
        s->on_air = (flags & 0x08) != 0;
        s->pitch = pitch_percent(get(b, n, 0x8C, 4));
        s->has_bpm = bpm != 0xFFFF;
        s->bpm = s->has_bpm ? (double)bpm / 100 : 0;
        s->has_beat = beat != 0xFFFFFFFFLL;
        s->beat = s->has_beat ? (int32_t)beat : 0;
        s->beat_in_bar = b[0xA6];
        s->has_cue = cue != 0x01FF;
        s->beats_to_cue = s->has_cue ? (int)cue : 0;
        s->sync_number = (int)get(b, n, 0x84, 4);
        s->handoff_to = b[0x9F] == 0xFF || b[0x9F] == 0 ? -1 : b[0x9F];
        s->bpm_only = (flags & 0x02) != 0;
        s->has_fader = 1;
        s->fader_pitch = pitch_percent(get(b, n, 0x98, 4));
        p3 = b[0x9D];
        s->reverse = p3 == 0x01 && s->playing;
        s->vinyl = p3 != 0x0D;
        s->slipping = p3 == 0x0B;
        s->jog_held = s->playing && (b[0x8B] & 0x04) != 0;
        if (n >= 0x16Cu) {
            s->master_tempo = b[0x158] == 1;
            s->has_key = b[0x15C] < 12 && b[0x15D] <= 1;
            for (i = 0; i < 3u; i++)
                s->key[i] = b[0x15C + i];
            s->key_shift_cents = get(b, n, 0x164, 8);
        }
        if (n >= 0x1CAu && get(b, n, 0x1BE, 4) != 0) {
            s->has_loop = 1;
            s->loop_start_ms = (int32_t)(get(b, n, 0x1B6, 4) * 65536 / 1000);
            s->loop_end_ms = (int32_t)(get(b, n, 0x1BE, 4) * 65536 / 1000);
            s->loop_beats = (int)get(b, n, 0x1C8, 2);
        }
        return p->kind = DJL_STATUS;
    }
    case 0x26:
    case 0x27:
    case 0x2A:
        if (n < 0x28u)
            return DJL_NONE;
        p->u.ctl.from = b[0x21];
        p->u.ctl.yielded = 0;
        if (b[0x0A] == 0x26) {
            p->u.ctl.what = DJL_HANDOFF_REQUEST;
            return p->kind = DJL_CONTROL;
        }
        if (n < 0x2Cu)
            return DJL_NONE;
        if (b[0x0A] == 0x27) {
            p->u.ctl.what = DJL_HANDOFF_RESPONSE;
            p->u.ctl.yielded = b[0x2B] == 1;
            return p->kind = DJL_CONTROL;
        }
        if (b[0x2B] == 0x01)
            p->u.ctl.what = DJL_BECOME_MASTER;
        else if (b[0x2B] == 0x10)
            p->u.ctl.what = DJL_SYNC_ON;
        else if (b[0x2B] == 0x20)
            p->u.ctl.what = DJL_SYNC_OFF;
        else
            return DJL_NONE;
        return p->kind = DJL_CONTROL;
    default:
        return DJL_NONE;
    }
}

/* --------------------------------------------------------------------- keys */
static const uint8_t MINOR_ACC[12] = {0, 0xFF, 0, 0, 1, 0, 0xFF, 0, 0, 1, 0, 0xFF};
static const uint8_t MAJOR_ACC[12] = {0, 0xFF, 0, 0xFF, 0, 0, 1, 0, 0xFF, 0, 0xFF, 0};

static djl_key_t key_make(int tonic, int major, int off)
{
    djl_key_t k;
    k.tonic = (tonic % 12 + 12) % 12;
    k.major = (uint8_t)(major != 0);
    k.off_key = (uint8_t)(off != 0);
    return k;
}
static int key_signature(djl_key_t k) { return k.major ? k.tonic : (k.tonic + 3) % 12; }

void djl_key_bytes(djl_key_t k, uint8_t out[3])
{
    int sig = key_signature(k);
    out[0] = (uint8_t)sig;
    out[1] = k.major;
    out[2] = k.off_key ? 0x64 : (k.major ? MAJOR_ACC : MINOR_ACC)[sig];
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

int djl_key_parse(const char *s, djl_key_t *k)
{
    static const int LETTER[7] = {9, 11, 0, 2, 4, 5, 7};   /* A .. G */
    int tonic, c, i;
    char mode[12];
    while (*s == ' ' || *s == '\t')
        s++;
    if (!*s)
        return 0;
    if (*s >= '0' && *s <= '9') {        /* Camelot: 8A = Am, 8B = C, 7 semitones a step */
        int n = 0;
        while (*s >= '0' && *s <= '9')
            n = n * 10 + (*s++ - '0');
        if (n < 1 || n > 12)
            return 0;
        c = lower(*s);
        if (c == 'a')
            *k = key_make(9 + (n - 8) * 7, 0, 0);
        else if (c == 'b')
            *k = key_make((n - 8) * 7, 1, 0);
        else
            return 0;
        return 1;
    }
    c = lower(*s);
    if (c < 'a' || c > 'g')
        return 0;
    tonic = LETTER[c - 'a'];
    s++;
    if (*s == '#') {
        tonic++;
        s++;
    } else if ((unsigned char)s[0] == 0xE2 && (unsigned char)s[1] == 0x99 && (unsigned char)s[2] == 0xAF) {
        tonic++;                         /* U+266F sharp */
        s += 3;
    } else if (*s == 'b') {
        tonic--;
        s++;
    } else if ((unsigned char)s[0] == 0xE2 && (unsigned char)s[1] == 0x99 && (unsigned char)s[2] == 0xAD) {
        tonic--;                         /* U+266D flat */
        s += 3;
    }
    while (*s == ' ' || *s == '\t')
        s++;
    for (i = 0; i < 11 && s[i]; i++)
        mode[i] = (char)lower((unsigned char)s[i]);
    mode[i] = 0;
    while (i > 0 && (mode[i - 1] == ' ' || mode[i - 1] == '\t'))
        mode[--i] = 0;
    {
        int maj = mode[0] == 'm' && mode[1] == 'a' && mode[2] == 'j';
        int minor = (mode[0] == 'm' && !maj) || (mode[0] == 'm' && mode[1] == 'i' && mode[2] == 'n' && !mode[3]);
        if (!(mode[0] == 0 || minor || maj))
            return 0;
        *k = key_make(tonic, !minor, 0);
    }
    return 1;
}

djl_key_t djl_key_at_tempo(djl_key_t k, double pitch, int master_tempo)
{
    double semis, nearest, d;
    djl_key_t r;
    if (master_tempo || !(pitch > -100))
        return k;
    semis = 12 * djl_log2(1 + pitch / 100);
    nearest = (double)djl_round(semis);
    r = key_make(k.tonic + (int)nearest, k.major, k.off_key);
    d = semis - nearest;
    r.off_key = (uint8_t)((d < 0 ? -d : d) > 0.25);
    return r;
}

const char *djl_key_name(djl_key_t k, char out[8])
{
    static const char *const SHARP[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    static const char *const FLAT[12] = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};
    const char *n = ((k.major ? MAJOR_ACC : MINOR_ACC)[key_signature(k)] == 1 ? SHARP : FLAT)[k.tonic];
    int i = 0;
    while (*n)
        out[i++] = *n++;
    if (!k.major)
        out[i++] = 'm';
    out[i] = 0;
    return out;
}
