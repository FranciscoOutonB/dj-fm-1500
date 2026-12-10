/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* fm1-decks against Foton, byte for byte: runs a scenario (tests/parity/NAME.txt, the language of tools/parity/
 * foton_gen.swift) through the firmware's own djl.c / deck.c / pdb.c / anlz.c and prints the same lines Foton's
 * reference prints. tools/parity/run.sh compares the two (and keeps Foton's in tests/parity/expected/).
 *   cc -O2 -std=c99 -Iapp app/tests/parity.c app/djl.c app/deck.c app/pdb.c app/anlz.c app/fat.c -o parity
 *   ./parity SCENARIO */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "djl.h"
#include "deck.h"
#include "pdb.h"
#include "anlz.h"
#include "fat.h"

static deck_t decks[4];
static int ndecks;
static deck_shared_t sh = {0, -1, 1};
static int last_beat[4];

static void f6(char *o, double d) { sprintf(o, "%.6f", d); }
static void optd(char *o, int has, double d)
{
    if (has)
        f6(o, d);
    else
        strcpy(o, "nil");
}
static void opti(char *o, int has, long v)
{
    if (has)
        sprintf(o, "%ld", v);
    else
        strcpy(o, "nil");
}

static void parsed(const uint8_t *b, uint32_t n)
{
    djl_packet_t p;
    char a[32], c[32], d[32], e[32], g[32], h[32], k[40], l[64];
    switch (djl_parse(b, n, &p)) {
    case DJL_CONTROL: {
        static const char *const W[] = {"sync_on", "sync_off", "master", "request", "response"};
        if (p.u.ctl.what == DJL_HANDOFF_RESPONSE)
            printf("= C response %d %d\n", p.u.ctl.from, p.u.ctl.yielded);
        else
            printf("= C %s %d\n", W[p.u.ctl.what], p.u.ctl.from);
        return;
    }
    case DJL_ANNOUNCE:
        printf("= A %s|%d|%d.%d.%d.%d\n", p.u.ann.name, p.u.ann.number, p.u.ann.ip[0], p.u.ann.ip[1], p.u.ann.ip[2],
               p.u.ann.ip[3]);
        return;
    case DJL_BEAT:
        f6(a, p.u.beat.bpm);
        f6(c, p.u.beat.pitch);
        printf("= B %d %s %s %d %d\n", p.u.beat.device, a, c, p.u.beat.beat_in_bar, p.u.beat.next_beat_ms);
        return;
    case DJL_POSITION:
        f6(a, p.u.pos.pitch);
        optd(c, p.u.pos.has_bpm, p.u.pos.eff_bpm);
        printf("= P %d %d %d %s %s\n", p.u.pos.device, p.u.pos.track_len_s, p.u.pos.position_ms, a, c);
        return;
    case DJL_STATUS: {
        const djl_status_t *s = &p.u.st;
        f6(a, s->pitch);
        optd(c, s->has_bpm, s->bpm);
        opti(d, s->has_beat, s->beat);
        opti(e, s->has_cue, s->beats_to_cue);
        opti(g, s->handoff_to >= 0, s->handoff_to);
        optd(h, s->has_fader, s->fader_pitch);
        if (s->has_key)
            sprintf(k, "%d,%d,%d", s->key[0], s->key[1], s->key[2]);
        else
            strcpy(k, "nil");
        if (s->has_loop)
            sprintf(l, "%d,%d,%d", s->loop_start_ms, s->loop_end_ms, s->loop_beats);
        else
            strcpy(l, "nil");
        printf("= S %d %s|%d %d %d %u %d %d%d%d%d %s %s %s %d %s %d %s %d %s %d%d%d%d%d %s %lld %s\n", s->device,
               s->name, s->track_player, s->track_slot, s->track_type, s->rekordbox_id, s->play_state, s->playing,
               s->master, s->synced, s->on_air, a, c, d, s->beat_in_bar, e, s->sync_number, g, s->bpm_only, h,
               s->reverse, s->vinyl, s->slipping, s->jog_held, s->master_tempo, k, (long long)s->key_shift_cents, l);
        return;
    }
    default:
        printf("= none\n");
    }
}

static void out(int port, const uint8_t *b, uint32_t n)
{
    uint32_t i;
    printf("%d ", port);
    for (i = 0; i < n; i++)
        printf("%02x", b[i]);
    printf("\n");
    parsed(b, n);
}

static deck_t *deck(int n)
{
    int i;
    for (i = 0; i < ndecks; i++)
        if (decks[i].number == n)
            return &decks[i];
    fprintf(stderr, "no deck %d\n", n);
    exit(2);
}

static void emit(double t)
{
    static uint8_t b[DJL_MAX_LEN];
    int i;
    for (i = 0; i < ndecks; i++) {   /* DJLinkSimulator.packets: status, position, then a beat if one started */
        djl_status_t s;
        djl_position_t p;
        djl_beat_t bt;
        deck_status(&decks[i], t, &sh, &s);
        out(50002, b, djl_enc_status(b, &s, DJL_NAME));
        deck_position_pkt(&decks[i], t, &p);
        out(50001, b, djl_enc_position(b, &p, DJL_NAME));
        if (deck_beat(&decks[i], t, &last_beat[i], &bt))
            out(50001, b, djl_enc_beat(b, &bt, DJL_NAME));
    }
}

/* ------------------------------------------------------------ rekordbox files */
typedef struct {
    FILE *f;
} file_src_t;
static int file_read(void *ctx, uint32_t off, uint8_t *buf, uint32_t n)
{
    FILE *f = ((file_src_t *)ctx)->f;
    if (fseek(f, (long)off, SEEK_SET))
        return -1;
    return (int)fread(buf, 1, n, f);
}

static void dump_pdb(const char *path)
{
    static pdb_t db;
    file_src_t src;
    pdb_track_t t;
    uint32_t ids[4096], n = 0, i, j;
    src.f = fopen(path, "rb");
    if (!src.f || pdb_open(&db, file_read, &src)) {
        printf("pdb: cannot read %s\n", path);
        return;
    }
    {
        pdb_iter_t it;
        pdb_iter_begin(&db, &it);
        while (n < 4096u && pdb_iter_next(&db, &it, &t) > 0)
            ids[n++] = t.id;
    }
    for (i = 1; i < n; i++)                   /* by id, as the reference prints them */
        for (j = i; j > 0 && ids[j - 1] > ids[j]; j--) {
            uint32_t x = ids[j];
            ids[j] = ids[j - 1];
            ids[j - 1] = x;
        }
    for (i = 0; i < n; i++) {
        char bpm[32];
        if (pdb_track_by_id(&db, ids[i], &t, PDB_WANT_ALL) <= 0)
            continue;
        f6(bpm, (double)t.bpm100 / 100);
        printf("T %u|%s|%s|%s|%s|%u|%s\n", t.id, t.title, t.artist, t.key, bpm, t.dur_s, t.anlz);
    }
    fclose(src.f);
}

static void dump_anlz(const char *path)
{
    file_src_t src;
    track_t t;
    uint32_t i;
    memset(&t, 0, sizeof t);
    src.f = fopen(path, "rb");
    if (!src.f || anlz_load(file_read, &src, 0xFFFFFFFFu, &t)) {
        printf("anlz: cannot read %s\n", path);
        return;
    }
    printf("G %u\n", t.grid.n);
    for (i = 0; i < t.grid.n; i++) {
        char bpm[32];
        f6(bpm, grid_bpm(&t.grid, i));
        printf("g %d %s %u\n", grid_bar(&t.grid, i), bpm, grid_time(&t.grid, i));
    }
    for (i = 0; i < t.ncues; i++)
        printf("c %u\n", t.cues[i]);
    {
        static uint8_t w[ANLZ_WAVE];
        uint32_t n = anlz_preview(file_read, &src, 0xFFFFFFFFu, w);
        if (n) {
            printf("w %u", n);
            for (i = 0; i < n; i++)
                printf("%c%u", i ? ',' : ' ', w[i]);
            printf("\n");
        }
    }
    grid_free(&t.grid);
    fclose(src.f);
}

int main(int argc, char **argv)
{
    static char line[512];
    FILE *f;
    if (argc < 2 || !(f = fopen(argv[1], "r"))) {
        fprintf(stderr, "usage: parity SCENARIO\n");
        return 2;
    }
    while (fgets(line, sizeof line, f)) {
        char *w[8], *p = line;
        int nw = 0, n;
        double t = 0;
        static uint8_t b[DJL_MAX_LEN];
        if (line[0] == '#')                       /* (comments: whole lines; "#" is a sharp in keys) */
            continue;
        while (nw < 8) {
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
                *p++ = 0;
            if (!*p)
                break;
            w[nw++] = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
                p++;
        }
        if (!nw)
            continue;
        if (!strcmp(w[0], "at")) {
            t = atof(w[1]);
            memmove(w, w + 2, (size_t)(nw - 2) * sizeof w[0]);
            nw -= 2;
        }
        n = nw > 1 ? atoi(w[1]) : 0;
        if (!strcmp(w[0], "deck")) {
            track_t tr;
            deck_t *d = &decks[ndecks];
            memset(&tr, 0, sizeof tr);
            snprintf(tr.title, sizeof tr.title, "Track %d", n);
            tr.dur_s = atoi(w[3]);
            tr.has_bpm = 1;
            tr.bpm = atof(w[2]);
            tr.has_key = (uint8_t)djl_key_parse("8A", &tr.key);
            tr.ncues = 1;                         /* makeTrack's memory point "Inicio" at 0 */
            tr.cues[0] = 0;
            grid_constant(&tr.grid, tr.bpm, tr.dur_s);
            deck_init(d, n);
            deck_load(d, &tr, (uint32_t)atoi(w[4]), 0, 0);
            last_beat[ndecks++] = 0;
        } else if (!strcmp(w[0], "master"))
            sh.master_deck = n;
        else if (!strcmp(w[0], "handoff"))
            sh.handoff_to = w[1][0] == '-' ? -1 : n;
        else if (!strcmp(w[0], "syncn"))
            sh.sync_number = n;
        else if (!strcmp(w[0], "play"))
            deck_set_playing(deck(n), 1, t);
        else if (!strcmp(w[0], "pause"))
            deck_set_playing(deck(n), 0, t);
        else if (!strcmp(w[0], "pitch"))
            deck_set_pitch(deck(n), atof(w[2]), t);
        else if (!strcmp(w[0], "seek"))
            deck_seek(deck(n), (double)atoi(w[2]), t);
        else if (!strcmp(w[0], "reverse"))
            deck_set_reverse(deck(n), w[2][0] == '1', t);
        else if (!strcmp(w[0], "onair"))
            deck(n)->on_air = (uint8_t)(w[2][0] == '1');
        else if (!strcmp(w[0], "cue")) {
            deck(n)->has_cue_point = (uint8_t)(w[2][0] != '-');
            deck(n)->cue_point_ms = atof(w[2]);
        } else if (!strcmp(w[0], "loop"))
            deck_set_loop(deck(n), 1, atof(w[2]), atof(w[3]), w[4][0] == '1', t);
        else if (!strcmp(w[0], "noloop"))
            deck_set_loop(deck(n), 0, 0, 0, 0, t);
        else if (!strcmp(w[0], "set")) {
            deck_t *d = deck(n);
            int v = w[3][0] == '1';
            if (!strcmp(w[2], "synced"))
                d->synced = (uint8_t)v;
            else if (!strcmp(w[2], "bpmonly"))
                d->bpm_only = (uint8_t)v;
            else if (!strcmp(w[2], "vinyl"))
                d->vinyl = (uint8_t)v;
            else if (!strcmp(w[2], "slip"))
                d->slip = (uint8_t)v;
            else if (!strcmp(w[2], "mt"))
                d->master_tempo = (uint8_t)v;
            else if (!strcmp(w[2], "keyshift"))
                d->key_shift = atoi(w[3]);
            else if (!strcmp(w[2], "fader")) {
                d->has_fader = (uint8_t)(w[3][0] != '-');
                d->fader_pitch = atof(w[3]);
            } else if (!strcmp(w[2], "jog"))
                d->jog_held = (uint8_t)v;
            else if (!strcmp(w[2], "cueplay"))
                d->cue_playing = (uint8_t)v;
        } else if (!strcmp(w[0], "emit"))
            emit(t);
        else if (!strcmp(w[0], "keepalive")) {
            int dev = atoi(w[2]);
            uint8_t mac[6] = {0x02, 0x46, 0x54, 0x4E, 0, (uint8_t)dev}, ip[4] = {192, 168, 1, (uint8_t)dev};
            char name[32];
            int i;
            snprintf(name, sizeof name, "%s", w[1]);
            for (i = 0; name[i]; i++)
                if (name[i] == '_')
                    name[i] = ' ';
            out(50000, b, djl_keepalive(b, name, dev, mac, ip, atoi(w[3])));
        } else if (!strcmp(w[0], "control")) {
            int k = !strcmp(w[1], "sync_on") ? DJL_SYNC_ON : !strcmp(w[1], "sync_off") ? DJL_SYNC_OFF
                  : !strcmp(w[1], "master") ? DJL_BECOME_MASTER : !strcmp(w[1], "request") ? DJL_HANDOFF_REQUEST
                  : DJL_HANDOFF_RESPONSE;
            out(50001, b, djl_enc_control(b, k, atoi(w[2]), nw > 3 && w[3][0] == '1', DJL_NAME));
        } else if (!strcmp(w[0], "key")) {
            djl_key_t k;
            if (djl_key_parse(w[1], &k)) {
                uint8_t kb[3];
                djl_key_bytes(djl_key_at_tempo(k, atof(w[2]), w[3][0] == '1'), kb);
                printf("K %s %s %s %d,%d,%d\n", w[1], w[2], w[3], kb[0], kb[1], kb[2]);
            } else
                printf("K %s %s %s nil\n", w[1], w[2], w[3]);
        } else if (!strcmp(w[0], "pdb"))
            dump_pdb(w[1]);
        else if (!strcmp(w[0], "anlz"))
            dump_anlz(w[1]);
        else {
            fprintf(stderr, "?: %s\n", w[0]);
            return 2;
        }
    }
    return 0;
}
