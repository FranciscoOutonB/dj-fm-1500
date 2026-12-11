/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* DJ-FM 1500 (app.h): the decks, the USB drives' tracks, the screen and the controls. Part of the unity build
 * (device/unity.c, host/plat_host.c), after the platform: gfx.c (and on the device felucca-bsp's USB host) in scope.
 *
 * Three pages: DECKS (HOME: the decks and the mixer at once), BROWSE (HOME again: the only way in), NET (GLO). Two decks, mixed (mixer.c).
 * The keys: an octave a deck, deck 1 from the lowest F, deck 2 an octave up (a key touched puts its deck in focus):
 *   F CUE (paused: the cue point here, played while held, back to it when let go; playing: back to it, stopped)
 *   G PLAY / PAUSE (with CUE held: keeps playing)   A / B nudge slower / faster while held (4 %)
 *   C a beat loop of 4 (again: out)   D / E beat jump back / forward
 *   F# LOOP IN   G# LOOP OUT   A# RELOOP / EXIT   C# / D# the loop halved / doubled (no loop: the beat jump's size)
 *   the three top keys, on the deck in focus: F5 / G5 the memory point before / after, F#5 a memory point here
 *   OCT- / OCT+ the track picked in BROWSE into deck 1 / 2 (not into a deck playing on air)
 * HOT CUE mode (ARP): F# G# A# C C# D D# E of a deck's octave are hot cues 1 .. 8 (set: the deck goes there
 *   playing; none: set here; REC held: cleared); F, G, A, B stay CUE, PLAY and the nudge
 * Paused, the nudge keys search finely (a touch 10 ms; held: on at half speed, then twice)
 * The buttons (every one lit dim, bright with its function on) and knobs, on the deck in focus:
 *   SEL sync (tempo and beat to the master's, or to the other deck)     ENV master tempo (key lock); ENV held +
 *   SELECT the pitch range (+-6, +-10, +-16 %, WIDE)     SEQ the pitch back to 0     LFO tempo master
 *   ARP HOT CUE mode     FX the keys are effects (held + ALGO: their mix)
 *   REC a memory point here     PLAY, EDIT nothing yet     (play and cue: the keys only)
 *   DECKS: K1 HI, K2 MID, K3 LOW, K4 the filter (each held at its middle for a moment as it passes), PRESET the
 *       channel's fader, ALGO the crossfader; SELECT the pitch (the range's fine steps; turned fast, coarse)
 *   HOME: DECKS / BROWSE     GLO: SETTINGS (MUSIC FROM: USB drives or the computer), again DIAG
 *   BROWSE: SELECT the track, PRESET all tracks or a playlist, SEL the order, OCT- / OCT+ load into deck 1 / 2
 *   NET: SELECT a row, PRESET its value, SEL looks for networks, SAVE joins (a password typed with SELECT,
 *        OCT+ / OCT- next / back, SAVE joins, HOME leaves it) or applies MUSIC FROM */
#include <string.h>
#include <stdlib.h>
#include "djl.c"
#include "deck.c"
#include "master.c"
#include "link.c"
#include "dbsrv.c"                       /* the dbserver (net.c serves it on TCP 12523 / 1051) */
#include "fat.c"
#define PDB_MAX_TRACKS 6000u              /* 48 KB of index at most: the heap is WiFi's too */
#include "pdb.c"
#include "anlz.c"
#ifndef PLAT_HOST
#include "usbmsc.c"
#endif
static void midi_drop(void);
#include "pcdrive.c"                      /* the computer as the drive (tools/fm1_drive.py), with SEQ off */

enum { PG_DECKS, PG_BROWSE, PG_NET, PG_DIAG };
static const uint8_t JUMPS[] = {1, 2, 4, 8, 16, 32, 64};
/* the pitch ranges, as the players have them: the range (%), the fine step (K2) and the coarse one (K1), x 100 */
static const uint8_t RANGE[] = {6, 10, 16, 100}, RANGE_FINE[] = {2, 5, 5, 50}, RANGE_COARSE[] = {10, 10, 10, 100};
#define RANGE_DEFAULT 2u                 /* +-16 % */
/* the keys: an octave a deck (deck 1 from the lowest F, deck 2 an octave up), the same controls in each; the key
 * numbers are the semitones from that octave's F */
#define K_CUE 0                          /* F   CUE (held: plays from the cue point until let go) */
#define K_LOOP_IN 1                      /* F#  LOOP IN */
#define K_PLAY 2                         /* G   PLAY / PAUSE */
#define K_LOOP_OUT 3                     /* G#  LOOP OUT */
#define K_NUDGE_DN 4                     /* A   nudge: slower while held */
#define K_RELOOP 5                       /* A#  RELOOP / EXIT */
#define K_NUDGE_UP 6                     /* B   nudge: faster while held */
#define K_BEAT_LOOP 7                    /* C   a beat loop of 4 (the same again: out of it) */
#define K_LOOP_HALF 8                    /* C#  the loop halved */
#define K_JUMP_BACK 9                    /* D   beat jump back (C# / D# without a loop: its size) */
#define K_LOOP_DOUBLE 10                 /* D#  the loop doubled */
#define K_JUMP_FWD 11                    /* E   beat jump forward */
#define K_MEM_PREV 24                    /* (the three keys after deck 2's octave, on the deck in focus) F5 the memory
                                          * point before */
#define K_MEM_SET 25                     /* F#5 a memory point here (until the track is loaded again) */
#define K_MEM_NEXT 26                    /* G5  the memory point after */
/* HOT CUE mode (ARP): hot cues 1 .. 8 on the keys that are not CUE, PLAY or the nudge: F# G# A# C C# D D# E */
static const uint8_t HOTKEY[8] = {K_LOOP_IN, K_LOOP_OUT, K_RELOOP, K_BEAT_LOOP, K_LOOP_HALF, K_JUMP_BACK,
                                  K_LOOP_DOUBLE, K_JUMP_FWD};
#define HOT_KEEP (1u << K_CUE | 1u << K_PLAY | 1u << K_NUDGE_DN | 1u << K_NUDGE_UP)
#define NUDGE_PCT 4.0                    /* the nudge: the pitch this much away while held, then back */

static void scpy(char *d, const char *s, uint32_t size)   /* (strncpy, always ended) */
{
    uint32_t i;
    for (i = 0; i + 1u < size && s[i]; i++)
        d[i] = s[i];
    d[i] = 0;
}

/* ---------------------------------------------------------------- settings --- */
#define SET_VER 2u
typedef struct {
    uint8_t ver, ndecks, first, click, drives, jump, fxwet;   /* (fxwet: the effects' mix, 0..100 %) */
    uint8_t split;                       /* the output: 0 stereo, 1 left cue / right master, 2 left master / right cue */
} set_t;
static set_t set = {SET_VER, 2, 1, 0, 1, 2, 70, 0};   /* (drives 1: USB drives from the start) */
#define DRIVES_PC_ONCE 2u                /* (kept: the computer for the next start only, then the drives again) */

static void set_save(void) { plat_store_save(OBJ_SET, &set, sizeof set); }
static void set_load(void)
{
    set_t s;
    if (plat_store_load(OBJ_SET, &s, sizeof s) == (int)sizeof s && s.ver == SET_VER) {
        s.ndecks = (uint8_t)clamp(s.ndecks, 1, LK_DECKS);
        s.first = (uint8_t)clamp(s.first, 1, 7 - s.ndecks);
        s.jump = (uint8_t)clamp(s.jump, 0, (int32_t)sizeof JUMPS - 1);
        s.fxwet = (uint8_t)clamp(s.fxwet, 0, 100);
        s.split = (uint8_t)clamp(s.split, 0, 2);
        /* every start on the USB drives' side; the computer only for the start after MUSIC FROM asked for it (an
         * update, the computer's drive), the next on the drives again */
        if (s.drives == DRIVES_PC_ONCE) {
            s.drives = 1;
            plat_store_save(OBJ_SET, &s, sizeof s);
            s.drives = 0;
        } else
            s.drives = 1;
        set = s;
    }
}

/* ------------------------------------------------------------------- decks --- */
static lk_decks_t dk;                    /* the main loop's; the network side gets copies (lk_publish) */
#define NRETIRED 16
static struct {
    grid_t g;
    uint32_t seq;
} retired[NRETIRED];

static double now_s(void) { return (double)plat_ms() / 1000; }
static deck_t *focus(void) { return &dk.deck[clamp(dk.focus - set.first, 0, dk.ndecks - 1)]; }

/* the decks' preview waveforms (PWAV, anlz_preview): written by the main loop at a load, read by the screen and the
 * dbserver; on the heap, ANLZ_WAVE bytes */
static uint8_t *wave[LK_DECKS];
static uint16_t wave_n[LK_DECKS];
static int kept_cr(const void *p);      /* (in the cache RAM: never freed) */

/* the decks' .EXT (the analysis' second file): where its sections are (DB_PWV3: its entries; the others whole), found
 * at a load (id set last: the network side reads them); the main loop reads them for the dbserver a piece at a time
 * (ext_serve), into a deck's piece of memory (X_BUF bytes, heap), when the sound has bytes enough ahead */
#define X_BUF 1024u
enum { X_IDLE, X_ASKED, X_READING, X_READY, X_FAILED };
typedef struct {
    fat_file_t f;
    volatile uint32_t id;
    uint32_t off[DB_EXT_N], len[DB_EXT_N];
    /* the piece: section s's bytes at .. at + n, of track id, for who */
    uint8_t *buf;
    volatile uint8_t state, taken;
    uint8_t s;
    uint32_t xid, at, n, ms;
    const void *who, *queued;            /* the connection it is for; the one waiting its turn */
    uint32_t q_ms;
} ext_t;
static ext_t ext[LK_DECKS];

/* the decks' scrolling waveform: the .EXT's color detail (PWV5: 150 entries a second, 2 bytes each: red, green, blue
 * 3 bits each, the height 5) around the playhead, SC_NB blocks of SC_BLK entries kept a deck (heap), read from the
 * drive a block at a time by the main loop (sc_serve). Without PWV5, the monochrome detail (PWV3, a byte each: height
 * and whiteness) made into the same form. */
#define SC_BLK 256u
#define SC_NB 5
#define SC_SPAN 600                      /* the entries across the screen (4 s) */
typedef struct {
    uint8_t *buf;
    int32_t tag[SC_NB];                  /* the block each slot holds, -1 none */
    uint32_t id;                         /* the track it is for (0: none) */
    uint32_t off, n;                     /* the entries' place in the .EXT, their number */
    uint8_t bytes;                       /* an entry's in the file: 2 PWV5, 1 PWV3 */
    uint32_t miss_ms;                    /* a block on screen missing since */
} scroll_t;
static scroll_t sc[LK_DECKS];
static uint8_t sc_dirty;                 /* a block came in: the waveforms drawn again */

static int32_t sc_at(const scroll_t *s, int32_t e)   /* entry e (PWV5's form), -1 not here */
{
    uint32_t b, slot;
    const uint8_t *p;
    if (e < 0 || (uint32_t)e >= s->n || !s->buf)
        return -1;
    b = (uint32_t)e / SC_BLK, slot = b % SC_NB;
    if (s->tag[slot] != (int32_t)b)
        return -1;
    p = s->buf + 2u * (slot * SC_BLK + (uint32_t)e % SC_BLK);
    return p[0] << 8 | p[1];
}

/* the dbserver's view of a track loaded here (dbsrv.h): from the network side's copy of the decks (link.c's cur),
 * on its own task, so the grids it reads stay until it takes the next copy */
int db_track(uint32_t id, db_track_t *t)
{
    int i;
    for (i = 0; i < cur.ndecks && i < LK_DECKS; i++) {
        const deck_t *d = &cur.deck[i];
        if (!id || d->rekordbox_id != id)
            continue;
        memset(t, 0, sizeof *t);
        t->title = d->track.title;
        t->artist = d->track.artist;
        if (d->track.has_key)
            djl_key_name(d->track.key, t->key);
        t->dur_s = d->track.dur_s > 0 ? (uint32_t)d->track.dur_s : 0u;
        t->bpm100 = d->track.has_bpm ? (uint32_t)(d->track.bpm * 100 + 0.5) : 0u;
        t->grid = &d->track.grid;
        t->cues = d->track.cues;
        t->ncues = d->track.ncues;
        if (wave[i] && wave_n[i]) {      /* (rekordbox's PWAV, read with the track) */
            t->wave = wave[i];
            t->nwave = wave_n[i];
        }
        t->id = id;
        t->deck = (uint8_t)i;
        if (ext[i].id == id && ext[i].buf) {
            int s;
            for (s = 0; s < DB_EXT_N; s++)
                t->ext[s] = ext[i].len[s];
        }
        return 1;
    }
    return 0;
}
uint8_t db_device(void) { return (uint8_t)(cur.ndecks ? cur.deck[0].number : 1); }

/* (the network side's: the piece in memory, or asked for; two connections on one deck take turns) */
int db_ext(const void *who, const db_track_t *t, int s, uint32_t off, uint8_t *dst, uint32_t n)
{
    uint32_t now = plat_ms();
    ext_t *x;
    int mine;
    if (t->deck >= LK_DECKS)
        return -1;
    x = &ext[t->deck];
    mine = x->xid == t->id && x->s == s && off >= x->at && off < x->at + x->n;
    if (x->state == X_READY && mine) {
        uint32_t k = x->at + x->n - off;
        if (k > n)
            k = n;
        memcpy(dst, x->buf + (off - x->at), k);
        x->taken = 1;
        return (int)k;
    }
    if (x->state == X_FAILED && mine && x->who == who) {
        x->state = X_IDLE;
        return -1;
    }
    if (x->state == X_ASKED || x->state == X_READING ||
        ((x->state == X_READY || x->state == X_FAILED) && !x->taken && x->who != who && now - x->ms < 1000u) ||
        (x->queued && x->queued != who && now - x->q_ms < 1000u)) {
        if (!x->queued || now - x->q_ms >= 1000u)
            x->queued = who, x->q_ms = now;   /* (next: this one) */
        return 0;
    }
    if (x->queued == who)
        x->queued = 0;
    x->who = who;
    x->xid = t->id;
    x->s = (uint8_t)s;
    x->at = off;
    x->n = 1;                            /* (so a failure still matches) */
    x->ms = now;
    x->taken = 0;
    x->state = X_ASKED;
    return 0;
}

static void publish(void) { lk_publish(&dk); }

static void retire(grid_t *g)            /* a grid the network side may still read: freed once it has moved on */
{
    int i;
    if (!g->n && !g->d)
        return;
    for (i = 0; i < NRETIRED; i++)
        if (!retired[i].g.d && !retired[i].g.chk) {
            retired[i].g = *g;
            retired[i].seq = lk_published();
            memset(g, 0, sizeof *g);
            return;
        }
    if (lk_grid_unused(lk_published()))
        grid_free(g);                    /* (all taken, and the network side is between steps: free now) */
    else
        memset(g, 0, sizeof *g);         /* (all taken mid-step: left behind rather than freed under its reader) */
}
static void reap(void)
{
    int i;
    for (i = 0; i < NRETIRED; i++)
        if ((retired[i].g.d || retired[i].g.chk) && lk_grid_unused(retired[i].seq + 2u))
            grid_free(&retired[i].g), memset(&retired[i], 0, sizeof retired[i]);
}

static void decks_setup(void)            /* the players announced: set.first .. set.first + ndecks - 1 */
{
    int i;
    for (i = 0; i < LK_DECKS; i++) {
        deck_t *d = &dk.deck[i];
        if (i >= set.ndecks && d->rekordbox_id) {   /* (a deck taken away lets its track go) */
            grid_t old;
            static const track_t none;
            deck_load(d, &none, 0, now_s(), &old);
            retire(&old);
            d->rekordbox_id = 0;
        }
        if (i >= set.ndecks && wave[i] && !kept_cr(wave[i])) {
            free(wave[i]);
            wave[i] = 0;
            wave_n[i] = 0;
        }
        if (d->number != set.first + i) {
            if (!d->number) {
                deck_init(d, set.first + i);
                d->pitch_range = RANGE_DEFAULT;
            }
            d->number = set.first + i;
        }
    }
    dk.ndecks = set.ndecks;
    if (dk.focus < set.first || dk.focus >= set.first + set.ndecks)
        dk.focus = set.first;
    publish();
}

/* ----------------------------------------------------------------- the drive --- */
enum { LIB_NONE, LIB_STARTING, LIB_READY, LIB_FAILED };
#define VIS 9
static struct {
    int state;
    fat_t fs;
    fat_file_t pdbf;
    pdb_t db;
    int src;                             /* 0 all tracks, else playlist src - 1 (folders skipped) */
    uint32_t *ids, nids;                 /* a playlist's tracks */
    int sort;                            /* 0 the list's order, PDB_BY_ARTIST, PDB_BY_BPM (SEL on BROWSE) */
    uint16_t *ord;                       /* sorted: the list's positions in that order (malloc) */
    int32_t pick;
    char why[24];
    struct {
        uint32_t i, id, bpm100, dur;
        char title[40], artist[32];
    } vis[VIS];                          /* the rows on the screen, read once */
    uint8_t vis_ok[VIS];
    uint32_t gen;                        /* a new number each time the list changes */
} lib;

#ifdef PLAT_HOST
#include <stdio.h>
static FILE *disk;                       /* the script's "usbdisk FILE": a drive image */
static int disk_on, usb_host_on;
static int blk_raw(void *ctx, uint32_t lba, uint32_t count, uint8_t *buf)
{
    if (!set.drives)
        return pc_read(ctx, lba, count, buf);
    if (!disk || fseek(disk, (long)lba * 512L, SEEK_SET) || fread(buf, 512, count, disk) != count)
        return -1;
    return 0;
}
static int drive_poll(void) { return !set.drives ? pc_poll() : usb_host_on && disk_on ? 2 : 0; }
static const char *drive_diag(void) { return !set.drives ? pc_diag_text() : disk_on ? "READY (IMAGE)" : ""; }
#else
/* SEQ on: a USB drive through a powered hub; off: the computer's (tools/fm1_drive.py, pcdrive.c) */
static int blk_raw(void *ctx, uint32_t lba, uint32_t count, uint8_t *buf)
{
    return set.drives ? msc_read(ctx, lba, count, buf) : pc_read(ctx, lba, count, buf);
}
static int drive_poll(void) { return set.drives ? msc_poll() : pc_poll(); }
static const char *drive_diag(void) { return set.drives ? msc_diag_text() : pc_diag_text(); }
#endif

static void au_dg_reset(void);
static void au_idle(void);
/* the diagnostics (the DIAG page: GLO twice): the drive's reads, the main loop's longest wait, since SEL */
static struct {
    uint32_t reads, sectors, fails, read_ms, read_max, read_max_at;
    uint32_t loop_max, frames, since;
    uint32_t slow[3];                    /* reads of 50 ms and over, 200, 500 */
} dg;
/* what the main loop is at (the render counts its skips by it: audio.c au_render) */
enum { WH_ELSE, WH_SOUND_RD, WH_OTHER_RD, WH_DECODE, WH_DRAW, WH_NET, WH_N };
static volatile uint8_t dg_where;
static uint8_t wifi_parked;              /* the radio turned off for the decks (net_frame): off until the next start */
static void dg_reset(void)
{
    memset(&dg, 0, sizeof dg);
    dg.since = plat_ms();
    au_dg_reset();
}
/* the drive's sectors (fat.c's reader), timed */
static int blk_read(void *ctx, uint32_t lba, uint32_t count, uint8_t *buf)
{
    uint32_t t = plat_ms(), dt;
    uint8_t was = dg_where;
    int r;
    if (was != WH_SOUND_RD)
        dg_where = WH_OTHER_RD;
    r = blk_raw(ctx, lba, count, buf);
    dg_where = was;
    dt = plat_ms() - t;
    if (dt >= 50u)
        dg.slow[dt >= 500u ? 2 : dt >= 200u ? 1 : 0]++;
    au_idle();                           /* (the decks' frames decoded meanwhile: audio.c) */
    dg.reads++;
    dg.sectors += count;
    dg.read_ms += dt;
    if (r)
        dg.fails++;
    if (dt > dg.read_max)
        dg.read_max = dt, dg.read_max_at = lba;
    return r;
}

static void load_feed(void);
static int pdb_rd(void *ctx, uint32_t off, uint8_t *buf, uint32_t n)
{
    load_feed();                         /* (the playing deck fed between the database's reads) */
    return fat_read(&lib.fs, ctx, off, buf, n);
}

static void au_drive_gone(void);
static void lib_close(void)
{
    au_drive_gone();                     /* (the sound read from the drive stops first) */
    pdb_close(&lib.db);
    fat_unmount(&lib.fs);
    free(lib.ids);
    lib.ids = 0;
    lib.nids = 0;
    free(lib.ord);
    lib.ord = 0;
    lib.state = LIB_NONE;
    lib.gen++;
    memset(lib.vis_ok, 0, sizeof lib.vis_ok);
}

static void lib_fail(const char *why)
{
    lib_close();
    lib.state = LIB_FAILED;
    scpy(lib.why, why, sizeof lib.why);
}

static char *sput(char *d, const char *s);
static char *put_int(char *d, int32_t v);
static void lib_open(void)
{
    int r = fat_mount(&lib.fs, blk_read, 0);
    if (r) {
        lib_fail(r == -2 ? "NO MEMORY" : "NO FAT / EXFAT");
        return;
    }
    if (fat_open(&lib.fs, "/PIONEER/rekordbox/export.pdb", &lib.pdbf)) {
        lib_fail("NO REKORDBOX EXPORT");
        return;
    }
    r = pdb_open(&lib.db, pdb_rd, &lib.pdbf);
    if (r) {
        char w[24], *q;
        uint32_t ps = lib.db.page_size, nt = lib.db.npages_file;   /* (lib_fail clears the database) */
        if (r == -2)
            q = sput(w, "DATABASE: NO MEMORY");
        else if (r == -3)
            q = put_int(sput(put_int(sput(w, "DB HEADER P"), (int32_t)ps), " T"), (int32_t)nt);
        else
            q = sput(w, lib.pdbf.size < 4096u ? "DATABASE: TOO SMALL" : "DATABASE: READ FAILED");
        (void)q;
        lib_fail(w);
        return;
    }
    lib.state = LIB_READY;
    lib.src = 0;
    lib.pick = 0;
    lib.gen++;
    memset(lib.vis_ok, 0, sizeof lib.vis_ok);
    app_say("USB", lib.fs.label[0] ? lib.fs.label : "DRIVE READY");
}

static uint32_t lib_count(void) { return lib.state != LIB_READY ? 0 : lib.src ? lib.nids : lib.db.ntracks; }

static int lib_playlist(int k)           /* the k-th playlist that is not a folder: its index in db.pl, -1 none */
{
    uint32_t i;
    for (i = 0; i < lib.db.npl; i++)
        if (!lib.db.pl[i].folder && k-- == 0)
            return (int)i;
    return -1;
}

/* the list in lib.sort's order: its keys from the drive (a few seconds for thousands: the playing deck fed meanwhile,
 * pdb_rd), then the positions sorted by key (ties: the list's order) */
static void draw_header(void);
static void lib_sort_apply(void)
{
    uint32_t n = lib_count(), *key, gap, i;
    free(lib.ord);
    lib.ord = 0;
    lib.gen++;
    memset(lib.vis_ok, 0, sizeof lib.vis_ok);
    if (!lib.sort || n < 2u || n > 65535u)
        return;
    key = (uint32_t *)malloc(n * sizeof *key);
    lib.ord = (uint16_t *)malloc(n * sizeof *lib.ord);
    if (!key || !lib.ord || pdb_sort_keys(&lib.db, lib.src ? lib.ids : 0, n, lib.sort, key)) {
        free(key);
        free(lib.ord);
        lib.ord = 0;
        lib.sort = 0;
        app_say("SORT", key ? "COULD NOT READ" : "NO MEMORY");
        return;
    }
    for (i = 0; i < n; i++)
        lib.ord[i] = (uint16_t)i;
    for (gap = n / 2u; gap; gap = gap == 2u ? 1u : gap * 5u / 11u)   /* shell sort: key, then position */
        for (i = gap; i < n; i++) {
            uint16_t x = lib.ord[i];
            uint32_t j = i;
            while (j >= gap && (key[lib.ord[j - gap]] > key[x] ||
                                (key[lib.ord[j - gap]] == key[x] && lib.ord[j - gap] > x))) {
                lib.ord[j] = lib.ord[j - gap];
                j -= gap;
            }
            lib.ord[j] = x;
        }
    free(key);
}
static uint32_t lib_at(uint32_t i) { return lib.ord && i < lib_count() ? lib.ord[i] : i; }   /* (the list's position) */

static void lib_source(int src)
{
    int p = src ? lib_playlist(src - 1) : -1;
    if (src && p < 0)
        return;
    free(lib.ids);
    lib.ids = 0;
    lib.nids = 0;
    if (src) {
        lib.ids = malloc(1000u * sizeof *lib.ids);
        if (!lib.ids)
            return;
        lib.nids = (uint32_t)pdb_playlist_tracks(&lib.db, lib.db.pl[p].id, lib.ids, 1000);
    }
    lib.src = src;
    lib.pick = 0;
    lib_sort_apply();                    /* (the order kept from list to list) */
}

/* one character past ASCII as the fonts can draw it: 0 left out (a combining accent, macOS's decomposed "e" + U+0301;
 * the Spanish opening marks), '?' only for what has no Latin letter */
static char asc_map(uint32_t u)
{
    static const char LAT[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";   /* U+00C0.. */
    static const char L1[] = " !cLoY|S\"Ca<--R-o+23'uP.,1o>424?";                                     /* U+00A0.. */
    static const char LXA[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlL"
                              "lLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";      /* U+0100.. */
    if (u == 0xA1u || u == 0xBFu || (u >= 0x300u && u < 0x370u) || u == 0x200Bu || u == 0xFE0Fu || u == 0xFEFFu)
        return 0;
    if (u >= 0xA0u && u < 0xC0u)
        return L1[u - 0xA0u];
    if (u >= 0xC0u && u <= 0xFFu)
        return LAT[u - 0xC0u];
    if (u >= 0x100u && u < 0x180u)
        return LXA[u - 0x100u];
    if (u >= 0x2010u && u <= 0x2015u)
        return '-';
    if ((u >= 0x2018u && u <= 0x201Bu) || u == 0x2032u)
        return '\'';
    if ((u >= 0x201Cu && u <= 0x201Fu) || u == 0x2033u)
        return '"';
    if (u == 0x2026u || u == 0x2022u || u == 0x00B7u)
        return '.';
    if (u >= 0xFF01u && u <= 0xFF5Eu)  /* fullwidth ASCII */
        return (char)(u - 0xFF01u + 0x21u);
    return '?';
}

/* UTF-8 to what the fonts draw (ASCII) */
static void ascii(char *out, uint32_t size, const char *s)
{
    uint32_t n = 0;
    while (*s && n + 1u < size) {
        uint8_t c = (uint8_t)*s;
        if (c < 0x80u) {
            out[n++] = c >= 0x20u ? (char)c : ' ';
            s++;
        } else {
            uint32_t u = 0, k = c >= 0xF0u ? 3u : c >= 0xE0u ? 2u : 1u;
            u = c & (0x3Fu >> k);
            s++;
            while (k-- && ((uint8_t)*s & 0xC0u) == 0x80u)
                u = u << 6 | ((uint8_t)*s++ & 0x3Fu);
            char m = asc_map(u);
            if (m)
                out[n++] = m;
        }
    }
    out[n] = 0;
}

/* the i-th track of the list on the screen (row r of VIS), read from the drive */
static void lib_row(int r, uint32_t i)
{
    pdb_track_t t;
    uint32_t at = lib_at(i);
    int got = lib.src ? (at < lib.nids && pdb_track_by_id(&lib.db, lib.ids[at], &t, PDB_WANT_ALL))
                      : pdb_track_at(&lib.db, at, &t, PDB_WANT_ALL);
    lib.vis[r].i = i;
    lib.vis_ok[r] = 1;
    if (!got) {
        lib.vis[r].id = 0;
        strcpy(lib.vis[r].title, "?");
        lib.vis[r].artist[0] = 0;
        return;
    }
    lib.vis[r].id = t.id;
    lib.vis[r].bpm100 = t.bpm100;
    lib.vis[r].dur = t.dur_s;
    ascii(lib.vis[r].title, sizeof lib.vis[r].title, t.title);
    ascii(lib.vis[r].artist, sizeof lib.vis[r].artist, t.artist);
}

/* the picked track's row, read now if it was not yet (a load asks for it); -1 none */
static int lib_pick_row(void)
{
    int r = (int)(lib.pick - (int32_t)lib.vis[0].i);
    if (!lib_count() || r < 0 || r >= VIS)
        return -1;
    if (!lib.vis_ok[r] || lib.vis[r].i != (uint32_t)lib.pick)
        lib_row(r, (uint32_t)lib.pick);
    return lib.vis[r].id ? r : -1;
}

#include "audio.c"                       /* the tracks' sound */

static fat_file_t anlz_f;
/* a track's load reads for seconds (its rows, its analysis, its folders) from the same drive the other deck plays
 * from: that deck fed meanwhile, between whole reads (never inside one: fat.c's sector buffer is shared) */
static void load_feed(void)
{
    static uint32_t last;
    static uint8_t busy;
    uint32_t now = plat_ms();
    if (busy || now - last < 15u)
        return;
    busy = 1;
    last = now;
    au_step();
    busy = 0;
}
static int anlz_rd(void *ctx, uint32_t off, uint8_t *buf, uint32_t n)
{
    load_feed();
    return fat_read(&lib.fs, ctx, off, buf, n);
}

/* n bytes of the heap, only with SPARE more left after them (WiFi's packets come from it too); 0 none */
#define SPARE 16384u
static void *spare(uint32_t n)
{
    void *p = malloc(n + SPARE);
    if (!p)
        return 0;
    free(p);
    return malloc(n);
}

/* the waveforms' buffers (kept for the next track): from the cache's ways used as RAM (fm1.toml cache_ram_ways, 8 KB:
 * two decks' worth) while they last, so the heap keeps its room for the sound and WiFi; then spare's */
static uint8_t *cr_base, *cr_next;
static uint32_t cr_left;
static void cr_init(void)
{
    const struct plat_cache_ram *c = plat_cache_ram();
    if (c && c->base && c->bytes)
        cr_base = cr_next = c->base, cr_left = c->bytes;
}
static void *keep(uint32_t n)
{
    n = (n + 3u) & ~3u;
    if (n <= cr_left) {
        void *p = cr_next;
        cr_next += n;
        cr_left -= n;
        return p;
    }
    return spare(n);
}
static int kept_cr(const void *p) { return cr_base && (const uint8_t *)p >= cr_base && (const uint8_t *)p < cr_next; }
static void let_go(void *p)            /* (the cache RAM's never given back: kept for the next track) */
{
    if (!kept_cr(p))
        free(p);
}

/* the .EXT next to the track's ANLZ0000.DAT: its sections' places (ext[k]) */
static void load_ext(int k, const char *dat, uint32_t id)
{
    char path[PDB_PATH];
    uint32_t hl[DB_EXT_N];
    size_t n = strlen(dat);
    int s;
    if (n < 4u || n >= sizeof path || strcmp(dat + n - 4, ".DAT"))
        return;
    memcpy(path, dat, n - 3);
    memcpy(path + n - 3, "EXT", 4);
    if (fat_open(&lib.fs, path, &ext[k].f))
        return;
    anlz_sections(anlz_rd, &ext[k].f, ext[k].f.size, "PWV3PWV5PSSI", DB_EXT_N, ext[k].off, ext[k].len, hl);
    ext[k].off[DB_PWV3] += hl[DB_PWV3];   /* (the detail: its entries only) */
    ext[k].len[DB_PWV3] -= hl[DB_PWV3];
    for (s = 0; s < DB_EXT_N && !ext[k].len[s]; s++)
        ;
    if (s < DB_EXT_N && !ext[k].buf)
        ext[k].buf = (uint8_t *)keep(X_BUF);   /* (kept for the next track) */
    ext[k].id = id;
    if (ext[k].len[DB_PWV5] > hl[DB_PWV5] + 2u) {   /* the scrolling waveform: color, or else monochrome */
        sc[k].off = ext[k].off[DB_PWV5] + hl[DB_PWV5];
        sc[k].n = (ext[k].len[DB_PWV5] - hl[DB_PWV5]) / 2u;
        sc[k].bytes = 2;
    } else if (ext[k].len[DB_PWV3]) {
        sc[k].off = ext[k].off[DB_PWV3];
        sc[k].n = ext[k].len[DB_PWV3];
        sc[k].bytes = 1;
    } else
        return;
    if (!sc[k].buf)
        sc[k].buf = (uint8_t *)keep(SC_NB * SC_BLK * 2u);   /* (kept for the next track) */
    for (s = 0; s < SC_NB; s++)
        sc[k].tag[s] = -1;
    sc[k].id = sc[k].buf ? id : 0;
}

/* the main loop's: one block of a deck's scrolling waveform from the drive, if one on screen (or the next ahead) is
 * missing; while the sound is short of bytes, only one on screen, after 150 ms */
static void sc_serve(void)
{
    int k;
    for (k = 0; k < dk.ndecks && k < LK_DECKS; k++) {
        scroll_t *s = &sc[k];
        const deck_t *d = &dk.deck[k];
        int32_t c, b, b0, b1, want = -1;
        uint32_t slot, i, n;
        int r, seen;
        if (!s->id || s->id != d->rekordbox_id || ext[k].id != s->id || lib.state != LIB_READY)
            continue;
        c = (int32_t)(deck_position(d, now_s()) * 0.15);
        b0 = (c - SC_SPAN / 2) / (int32_t)SC_BLK, b1 = (c + SC_SPAN / 2) / (int32_t)SC_BLK;
        for (b = b0 < 0 ? 0 : b0; b <= b1 + 1 && want < 0; b++)
            if ((uint32_t)b * SC_BLK < s->n && s->tag[(uint32_t)b % SC_NB] != b)
                want = b;
        if (want < 0) {
            s->miss_ms = 0;
            continue;
        }
        seen = want <= b1;
        if (seen && !s->miss_ms)
            s->miss_ms = plat_ms() | 1u;
        if (!au_slack() && !(seen && plat_ms() - s->miss_ms > 150u))
            continue;
        slot = (uint32_t)want % SC_NB;
        n = s->n - (uint32_t)want * SC_BLK;
        if (n > SC_BLK)
            n = SC_BLK;
        s->tag[slot] = -1;
        r = fat_read(&lib.fs, &ext[k].f, s->off + (uint32_t)want * SC_BLK * s->bytes, s->buf + 2u * slot * SC_BLK,
                     n * s->bytes);
        if (r != (int)(n * s->bytes) || s->id != d->rekordbox_id)
            return;
        if (s->bytes == 1)               /* PWV3 (height, whiteness 3 bits) into PWV5's form: blue to white */
            for (i = n; i-- > 0;) {
                uint8_t v = s->buf[2u * slot * SC_BLK + i];
                uint32_t w = v >> 5u, h = v & 31u, e = w << 13 | w << 10 | 7u << 7 | h << 2;
                s->buf[2u * (slot * SC_BLK + i)] = (uint8_t)(e >> 8);
                s->buf[2u * (slot * SC_BLK + i) + 1u] = (uint8_t)e;
            }
        s->tag[slot] = want;
        s->miss_ms = 0;
        sc_dirty = 1;
        return;                          /* (one block a frame) */
    }
}

/* the main loop's: a piece asked for, read from the drive. The sound comes first (over the computer's drive the link
 * has little room for more than two tracks): while one plays, a piece only with 3/4 of every window ahead, at most one
 * every X_GAP ms, and one anyway after X_WAIT ms (the client's own wait is 3 s) */
#define X_GAP 1000u
#define X_WAIT 2200u
static void ext_serve(void)
{
    static uint32_t last;
    int k, playing, full = au_full(&playing);
    if (playing && plat_ms() - last < X_GAP)
        full = 0;
    for (k = 0; k < LK_DECKS; k++) {
        ext_t *x = &ext[k];
        uint32_t n;
        int r;
        if (x->state != X_ASKED || (!full && plat_ms() - x->ms < X_WAIT))
            continue;
        last = plat_ms();
        x->state = X_READING;
        if (x->xid != x->id || lib.state != LIB_READY || x->s >= DB_EXT_N || x->at >= x->len[x->s] || !x->buf) {
            x->state = X_FAILED;
            x->ms = plat_ms();
            continue;
        }
        n = x->len[x->s] - x->at;
        if (n > X_BUF)
            n = X_BUF;
        {
            uint32_t end = (x->off[x->s] + x->at + n) & ~511u;   /* (ends on a sector: the next starts on one) */
            if (n == X_BUF && end > x->off[x->s] + x->at)
                n = end - (x->off[x->s] + x->at);
        }
        r = fat_read(&lib.fs, &x->f, x->off[x->s] + x->at, x->buf, n);
        if (x->state != X_READING)       /* (a load meanwhile) */
            continue;
        x->n = r > 0 ? (uint32_t)r : 1u;
        x->ms = plat_ms();
        x->state = r > 0 ? X_READY : X_FAILED;
        return;
    }
}

/* a track from the drive into deck d: its row, its key, its grid and memory points (ANLZ), stopped at 0 */
static int load_track(deck_t *d, uint32_t id)
{
    pdb_track_t pt;
    track_t t;
    grid_t old;
    int k = (int)(d - dk.deck);
    if (lib.state != LIB_READY || !pdb_track_by_id(&lib.db, id, &pt, PDB_WANT_ALL))
        return -1;
    memset(&t, 0, sizeof t);
    ascii(t.title, sizeof t.title, pt.title);
    ascii(t.artist, sizeof t.artist, pt.artist);
    t.dur_s = (int)pt.dur_s;
    t.has_bpm = pt.bpm100 > 0;
    t.bpm = pt.bpm100 / 100.0;
    t.has_key = (uint8_t)djl_key_parse(pt.key, &t.key);
    au_reserve(k, 0);                    /* (the sound's memory first: the waveforms take only what is left) */
    wave_n[k] = 0;
    ext[k].id = 0;
    sc[k].id = 0;
    if (ext[k].state == X_ASKED)
        ext[k].state = X_FAILED;
    load_feed();
    if (pt.anlz[0] && !fat_open(&lib.fs, pt.anlz, &anlz_f)) {
        load_feed();
        anlz_load(anlz_rd, &anlz_f, anlz_f.size, &t);
        if (!wave[k])
            wave[k] = (uint8_t *)keep(ANLZ_WAVE);   /* (kept for the next track; none: no waveform drawn) */
        if (wave[k])
            wave_n[k] = (uint16_t)anlz_preview(anlz_rd, &anlz_f, anlz_f.size, wave[k]);
    }
    load_feed();
    load_ext(k, pt.anlz, id);
    load_feed();
    if (!t.grid.n && t.has_bpm && t.dur_s > 0)
        grid_constant(&t.grid, t.bpm, t.dur_s);
    deck_load(d, &t, id, now_s(), &old);
    d->on_air = 0;
    retire(&old);
    publish();
    au_load(k, pt.file, d->gen);
    return 0;
}

/* ------------------------------------------------------------- the controls --- */
static struct {
    int page;
    uint32_t btn, keys;
    char msg[2][28];
    uint32_t msg_until;
    uint8_t redraw, full;
    int net_pick;
    int typing;                          /* the password editor */
    char ssid[33], pass[64];
    int pass_n, ch;
    uint32_t light_h;
    uint32_t sel_ms;                     /* SELECT's last detent (fast: coarse pitch steps) */
    int8_t nudge[LK_DECKS];              /* a nudge held (-1 / 1) and the pitch it goes back to */
    double nudge_base[LK_DECKS];
    uint8_t hot, rec_used, env_used;     /* HOT CUE mode (ARP); REC / ENV held and used meanwhile */
    uint8_t fx, fx_used;                 /* FX mode (the keys are effects); FX held and ALGO turned meanwhile */
    uint8_t fxkey[LK_DECKS], rollkey[LK_DECKS];   /* the effect's / the roll's key held (index + 1), 0 none */
    int set_row;                         /* the settings page's row */
} ui;

void app_say(const char *a, const char *b)
{
    scpy(ui.msg[0], a ? a : "", sizeof ui.msg[0]);
    scpy(ui.msg[1], b ? b : "", sizeof ui.msg[1]);
    ui.msg_until = plat_ms() + 1500u;
    ui.redraw = 1;
}

static char *sput(char *d, const char *s)
{
    while (*s)
        *d++ = *s++;
    *d = 0;
    return d;
}
static char *put_int(char *d, int32_t v)
{
    char t[12];
    int k = 0;
    uint32_t u = v < 0 ? (uint32_t)-v : (uint32_t)v;
    if (v < 0)
        *d++ = '-';
    do
        t[k++] = (char)('0' + u % 10u);
    while (u /= 10u);
    while (k)
        *d++ = t[--k];
    *d = 0;
    return d;
}
static char *put_fix(char *d, int32_t v, int dec)   /* v / 10^dec with dec decimals */
{
    int32_t p = dec == 2 ? 100 : dec == 1 ? 10 : 1000;
    uint32_t u = v < 0 ? (uint32_t)-v : (uint32_t)v;
    char t[8];
    int k;
    if (v < 0)
        *d++ = '-';
    d = put_int(d, (int32_t)(u / (uint32_t)p));
    *d++ = '.';
    u %= (uint32_t)p;
    for (k = dec - 1; k >= 0; k--, u /= 10u)
        t[k] = (char)('0' + u % 10u);
    for (k = 0; k < dec; k++)
        *d++ = t[k];
    *d = 0;
    return d;
}
static char *put_time(char *d, int32_t ms)        /* m:ss.t */
{
    if (ms < 0)
        ms = 0;
    d = put_int(d, ms / 60000);
    *d++ = ':';
    *d++ = (char)('0' + ms / 10000 % 6);
    *d++ = (char)('0' + ms / 1000 % 10);
    *d++ = '.';
    *d++ = (char)('0' + ms / 100 % 10);
    *d = 0;
    return d;
}

static double effective_bpm(const deck_t *d, double pos)
{
    double b = d->track.grid.n ? grid_bpm(&d->track.grid, (uint32_t)(grid_index_at(&d->track.grid, pos) < 0 ? 0 :
                                                                       grid_index_at(&d->track.grid, pos)))
                               : d->track.bpm;
    return b * (1 + d->pitch / 100);
}

/* where the deck is in its beat: the beat in the bar (1..4; 0 no grid) and how far into that beat (0 .. 1) */
static int bar_beat(const deck_t *d, double pos, double *frac)
{
    const grid_t *g = &d->track.grid;
    int32_t i = g->n ? grid_index_at(g, pos) : -1;
    *frac = 0;
    if (i < 0)
        return 0;
    if ((uint32_t)i + 1u < g->n) {
        double a = grid_time(g, (uint32_t)i), b = grid_time(g, (uint32_t)i + 1u);
        *frac = b > a ? (pos - a) / (b - a) : 0;
    }
    return grid_bar(g, (uint32_t)i);
}

static void beat_jump(deck_t *d, int dir)
{
    const grid_t *g = &d->track.grid;
    double t = now_s(), pos = deck_position(d, t);
    int32_t i, j, n = JUMPS[set.jump];
    if (!d->rekordbox_id)
        return;
    if (g->n < 2) {
        double beat = d->track.bpm > 0 ? 60000 / d->track.bpm : 500;
        deck_seek(d, pos + dir * n * beat < 0 ? 0 : pos + dir * n * beat, t);
    } else {
        i = grid_index_at(g, pos);
        if (i < 0)
            i = 0;
        j = clamp(i + dir * n, 0, (int32_t)g->n - 1);
        deck_seek(d, (double)grid_time(g, (uint32_t)j) + (pos - (double)grid_time(g, (uint32_t)i)), t);
    }
    publish();
}

static double snap_beat(const deck_t *d, double pos)   /* the nearest beat of the grid (none: pos) */
{
    const grid_t *g = &d->track.grid;
    int32_t i = grid_index_at(g, pos);
    if (g->n && i >= 0) {
        double a = grid_time(g, (uint32_t)i), b = (uint32_t)i + 1u < g->n ? grid_time(g, (uint32_t)i + 1u) : a;
        return pos - a < b - pos ? a : b;
    }
    return pos;
}

static void cue(deck_t *d)
{
    double t = now_s(), pos = deck_position(d, t);
    if (!d->rekordbox_id)
        return;
    if (d->playing) {                    /* back to the cue point, stopped */
        deck_set_playing(d, 0, t);
        deck_seek(d, d->has_cue_point ? d->cue_point_ms : 0, t);
    } else {                             /* here becomes the cue point (on the nearest beat) */
        pos = snap_beat(d, pos);
        d->has_cue_point = 1;
        d->cue_point_ms = pos;
        deck_seek(d, pos, t);
    }
    publish();
}

static void memory_point(deck_t *d, int dir)
{
    double t = now_s(), pos = deck_position(d, t);
    int i, best = -1;
    for (i = 0; i < d->track.ncues; i++) {
        double c = d->track.cues[i];
        if (dir > 0 ? c > pos + 50 : c < pos - 500)
            best = dir > 0 ? (best < 0 ? i : best) : i;
    }
    if (best < 0)
        return;
    deck_seek(d, d->track.cues[best], t);
    d->has_cue_point = 1;
    d->cue_point_ms = d->track.cues[best];
    publish();
}

static void memory_add(deck_t *d)       /* a memory point at the deck's place (in memory only: the drive is not written) */
{
    uint32_t ms = (uint32_t)deck_position(d, now_s()), k;
    char t[12];
    if (!d->rekordbox_id || d->track.ncues >= TRACK_CUES)
        return;
    for (k = 0; k < d->track.ncues; k++)
        if (d->track.cues[k] + 100u > ms && ms + 100u > d->track.cues[k])
            return;                      /* (one there already) */
    k = d->track.ncues;
    while (k > 0 && d->track.cues[k - 1] > ms) {
        d->track.cues[k] = d->track.cues[k - 1];
        k--;
    }
    d->track.cues[k] = ms;
    d->track.ncues++;
    publish();
    put_time(t, (int32_t)ms);
    app_say("MEMORY", t);
}

static void pitch_exact(deck_t *d, double p)   /* (sync: to 0.01 %, within the range) */
{
    int32_t r = RANGE[d->pitch_range & 3u];
    p = p > r ? r : p < -r ? -r : p;
    deck_set_pitch(d, (double)djl_round(p * 100) / 100, now_s());
    publish();
}

static void set_pitch(deck_t *d, double p)   /* the pitch control: the range's resolution */
{
    int32_t q = RANGE_FINE[d->pitch_range & 3u], v = (int32_t)djl_round(p * 100);
    v = v >= 0 ? (v + q / 2) / q * q : -((-v + q / 2) / q * q);   /* (32-bit: CPU.md) */
    pitch_exact(d, (double)v / 100);
}

static void pitch_range(deck_t *d, int dir)
{
    int r = clamp((int32_t)d->pitch_range + dir, 0, (int32_t)sizeof RANGE - 1);
    char t[12];
    d->pitch_range = (uint8_t)r;
    set_pitch(d, d->pitch);              /* within the new range, on its steps */
    if (RANGE[r] == 100)
        sput(t, "WIDE");
    else
        sput(put_int(sput(t, "+-"), RANGE[r]), " %");
    app_say("PITCH RANGE", t);
}

/* ----------------------------------------------------------------- loops --- */
static double beat_ms_at(const deck_t *d, double pos)   /* the beat's length there (the grid's gap, or the BPM's) */
{
    const grid_t *g = &d->track.grid;
    int32_t i = grid_index_at(g, pos);
    if (g->n >= 2) {
        uint32_t k = i < 0 ? 0u : (uint32_t)i + 1u < g->n ? (uint32_t)i : g->n - 2u;
        return (double)(grid_time(g, k + 1u) - grid_time(g, k));
    }
    return d->track.bpm > 0 ? 60000 / d->track.bpm : 500;
}

/* the end of a loop of x8 / 8 beats from start, following the grid's beats (its tempo changes) */
static double loop_end_at(const deck_t *d, double start, int32_t x8)
{
    const grid_t *g = &d->track.grid;
    int32_t i = grid_index_at(g, start), j;
    double off, e;
    if (g->n < 2 || i < 0)
        return start + beat_ms_at(d, start) * x8 / 8;
    off = start - (double)grid_time(g, (uint32_t)i);
    j = i + x8 / 8;
    if ((uint32_t)j + 1u < g->n)
        e = grid_time(g, (uint32_t)j) + (double)(grid_time(g, (uint32_t)j + 1u) - grid_time(g, (uint32_t)j)) * (x8 % 8) / 8;
    else                                 /* (past the grid's end: its last beat's length on) */
        e = grid_time(g, g->n - 1u) + beat_ms_at(d, grid_time(g, g->n - 1u)) * ((j - (int32_t)g->n + 1) + (x8 % 8) / 8.0);
    return e + off;
}

static int32_t loop_x8(const deck_t *d)  /* the loop's length in eighths of a beat (0: none) */
{
    double b;
    if (!d->has_loop || d->loop_end_ms <= d->loop_start_ms)
        return 0;
    b = beat_ms_at(d, d->loop_start_ms);
    return b > 0 ? (int32_t)djl_round((d->loop_end_ms - d->loop_start_ms) * 8 / b) : 0;
}

static void loop_on(deck_t *d, double s, double e)   /* the loop set and on; a playhead past its end goes back in */
{
    double t = now_s(), pos;
    if (e > d->track.dur_s * 1000.0 && d->track.dur_s > 0)
        e = d->track.dur_s * 1000.0;
    if (e <= s + 1)
        return;
    deck_set_loop(d, 1, s, e, 1, t);
    d->loop_in = 0;
    pos = deck_position(d, t);
    if (pos >= e)
        deck_seek(d, s + djl_fmod(pos - s, e - s), t);
    else if (pos < s)
        deck_seek(d, s, t);
    publish();
}

static void loop_in(deck_t *d)           /* the in-point here (on the nearest beat): OUT closes the loop */
{
    double t = now_s(), pos = snap_beat(d, deck_position(d, t));
    if (!d->rekordbox_id)
        return;
    deck_set_loop(d, 0, pos, pos, 0, t);
    d->loop_in = 1;
    publish();
}

static void loop_out(deck_t *d)
{
    double t = now_s(), s = d->loop_start_ms, pos = deck_position(d, t), e;
    if (!d->rekordbox_id)
        return;
    if (!d->loop_in && !d->has_loop) {
        app_say("LOOP", "IN FIRST");
        return;
    }
    e = snap_beat(d, pos);
    if (e <= s + 1)                      /* (the nearest beat is the in-point: the next one) */
        e = loop_end_at(d, s, 8);
    loop_on(d, s, e);
}

static void reloop(deck_t *d)            /* in a loop: out of it; else back to the last one, on */
{
    double t = now_s();
    if (!d->has_loop)
        return;
    if (d->looping)
        deck_set_loop(d, 1, d->loop_start_ms, d->loop_end_ms, 0, t);
    else {
        deck_seek(d, d->loop_start_ms, t);
        loop_on(d, d->loop_start_ms, d->loop_end_ms);
    }
    publish();
}

static void beat_loop(deck_t *d, int beats)   /* from the beat playing, `beats` long; the same again: out of it */
{
    double t = now_s(), pos = deck_position(d, t), s;
    const grid_t *g = &d->track.grid;
    int32_t i = grid_index_at(g, pos);
    if (!d->rekordbox_id)
        return;
    if (d->looping) {
        if (loop_x8(d) == beats * 8) {
            deck_set_loop(d, 1, d->loop_start_ms, d->loop_end_ms, 0, t);
            publish();
        } else
            loop_on(d, d->loop_start_ms, loop_end_at(d, d->loop_start_ms, beats * 8));
        return;
    }
    s = g->n && i >= 0 ? (double)grid_time(g, (uint32_t)i) : pos;
    loop_on(d, s, loop_end_at(d, s, beats * 8));
}

static void loop_resize(deck_t *d, int dir)   /* halved (1/8 beat at least) or doubled (64 beats at most) */
{
    int32_t x = loop_x8(d);
    if (!d->has_loop || x <= 0) {        /* no loop: the beat jump's size instead (as a player's) */
        char t[16];
        set.jump = (uint8_t)clamp(set.jump + dir, 0, (int32_t)sizeof JUMPS - 1);
        sput(put_int(t, JUMPS[set.jump]), JUMPS[set.jump] == 1 ? " BEAT" : " BEATS");
        app_say("BEAT JUMP", t);
        return;
    }
    x = dir > 0 ? x * 2 : x / 2;
    if (x < 1 || x > 512)
        return;
    if (d->looping)
        loop_on(d, d->loop_start_ms, loop_end_at(d, d->loop_start_ms, x));
    else {
        deck_set_loop(d, 1, d->loop_start_ms, loop_end_at(d, d->loop_start_ms, x), 0, now_s());
        publish();
    }
}

/* ------------------------------------------------------------------ the effects --- */
/* FX mode: each deck's octave pads of effects, held. F F# G G#: ROLL 1/16 1/8 1/4 1/2 beat; A A# B: ECHO 1/4 1/2 1
 * beat; C C# D: REVERB short, medium, long; D# E: PHASER slow, fast (fx.c; the roll here) */
#define FXK_ROLL 9
static const struct { uint8_t kind, arg; } FXK[12] = {
    {FXK_ROLL, 16}, {FXK_ROLL, 8}, {FXK_ROLL, 4}, {FXK_ROLL, 2}, {FX_ECHO, 1}, {FX_ECHO, 2}, {FX_ECHO, 4},
    {FX_REV, 0}, {FX_REV, 1}, {FX_REV, 2}, {FX_PHASER, 0}, {FX_PHASER, 1}};
static struct {
    uint8_t div;                         /* rolling: 1/div beat; 0 not */
    double t0, pos0;                     /* when it started and where: the track runs on from there underneath */
} rl[LK_DECKS];

static uint32_t echo_len(const deck_t *d, int quarters)   /* the echo's delay, 11025 Hz samples (the buffer's at most) */
{
    double bpm = effective_bpm(d, deck_position(d, now_s()));
    uint32_t n;
    if (bpm < 40 || bpm > 300)
        bpm = 120;
    n = (uint32_t)(11025.0 * 60.0 / bpm * quarters / 4.0);
    while (n > FX_BUF)
        n /= 2u;
    return n;
}

static void roll_on(deck_t *d, int i, int div)   /* a loop of 1/div beat from the last 1/div before here */
{
    double t = now_s(), pos = deck_position(d, t), b, beat, len, s;
    const grid_t *g = &d->track.grid;
    int32_t gi = grid_index_at(g, pos);
    if (!d->rekordbox_id || (!d->playing && !rl[i].div))
        return;
    if (!rl[i].div)
        rl[i].t0 = t, rl[i].pos0 = pos;
    rl[i].div = (uint8_t)div;
    b = g->n && gi >= 0 ? (double)grid_time(g, (uint32_t)gi) : pos;
    beat = loop_end_at(d, b, 8) - b;
    if (beat < 100)
        beat = 500;
    len = beat / div;
    s = b + (double)(int32_t)((pos - b) / len) * len;
    loop_on(d, s, s + len);
}
static void roll_off(deck_t *d, int i)   /* out of the roll: where the track would be had it played on */
{
    double t = now_s(), to;
    if (!rl[i].div)
        return;
    rl[i].div = 0;
    to = rl[i].pos0 + (t - rl[i].t0) * 1000.0 * (1 + d->pitch / 100);
    if (d->track.dur_s > 0 && to > d->track.dur_s * 1000.0 - 1)
        to = d->track.dur_s * 1000.0 - 1;
    deck_set_loop(d, 0, to, to, 0, t);
    deck_seek(d, to, t);
    publish();
}

static void fx_key(deck_t *x, int i, int j)   /* key j of deck i's octave down: its effect */
{
    if (FXK[j].kind == FXK_ROLL) {
        roll_on(x, i, FXK[j].arg);
        if (rl[i].div)
            ui.rollkey[i] = (uint8_t)(j + 1);
        return;
    }
    if (fx_press(i, FXK[j].kind, FXK[j].kind == FX_ECHO ? echo_len(x, FXK[j].arg) : FXK[j].arg)) {
        app_say("FX", "NO MEMORY FOR IT");
        return;
    }
    ui.fxkey[i] = (uint8_t)(j + 1);
}

static void fx_keys(deck_t *x, int i, uint32_t kd, uint32_t ku, uint32_t kh)
{
    int j;
    for (j = 0; j < 12; j++)
        if (kd >> j & 1u)
            fx_key(x, i, j);
    for (j = 0; j < 12; j++) {
        int o, roll = FXK[j].kind == FXK_ROLL;
        if (!(ku >> j & 1u))
            continue;
        if (roll && ui.rollkey[i] == j + 1) {   /* let go: another of the roll's keys still held takes over, or out */
            ui.rollkey[i] = 0;
            for (o = 0; o < 12; o++)
                if (FXK[o].kind == FXK_ROLL && kh >> o & 1u)
                    fx_key(x, i, o);
            if (!ui.rollkey[i])
                roll_off(x, i);
        } else if (!roll && ui.fxkey[i] == j + 1) {
            ui.fxkey[i] = 0;
            for (o = 0; o < 12; o++)
                if (FXK[o].kind != FXK_ROLL && kh >> o & 1u)
                    fx_key(x, i, o);
            if (!ui.fxkey[i])
                fx_release(i);
        }
    }
}

static void fx_all_off(void)             /* out of FX mode: every roll and effect let go */
{
    int i;
    for (i = 0; i < dk.ndecks && i < AU_VOICES; i++) {
        roll_off(&dk.deck[i], i);
        fx_release(i);
        ui.fxkey[i] = ui.rollkey[i] = 0;
    }
}

static void fx_tick(void)                /* (each frame) the echoes' delays follow their decks' tempo */
{
    int i;
    for (i = 0; i < dk.ndecks && i < AU_VOICES; i++)
        if (fxc[i].kind == FX_ECHO && ui.fxkey[i])
            fxc[i].len = echo_len(&dk.deck[i], FXK[ui.fxkey[i] - 1].arg);
}

static char *fx_tag(char *t, int i)      /* "ROLL 1/8", "ECHO 1/2", "REV M", "PHASE" ... ; "" none */
{
    static const char *const RV[3] = {"REV S", "REV M", "REV L"};
    *t = 0;
    if (rl[i].div)
        return put_int(sput(t, "ROLL 1/"), rl[i].div);
    switch (fxc[i].kind) {
    case FX_ECHO:
        return sput(t, !ui.fxkey[i] ? "ECHO" : FXK[ui.fxkey[i] - 1].arg == 4 ? "ECHO 1" :
                       FXK[ui.fxkey[i] - 1].arg == 2 ? "ECHO 1/2" : "ECHO 1/4");
    case FX_REV:
        return sput(t, RV[fxc[i].len > 2u ? 2u : fxc[i].len]);
    case FX_PHASER:
        return sput(t, "PHASE");
    }
    return t;
}

static char *put_beats(char *q, int32_t x8)   /* 4, 1/2, 1/8, 3.5 ... */
{
    if (x8 % 8 == 0)
        return put_int(q, x8 / 8);
    if (x8 < 8 && 8 % x8 == 0)
        return put_int(sput(q, "1/"), 8 / x8);
    return put_fix(q, x8 * 125 / 100, 1);
}

/* the tempo master among ours: the one Pro DJ Link named (MASTER, ARP); none named (no WiFi, or MASTER never
 * pressed: sync followed nothing): one of ours that is loaded and not in sync, a playing one first. 0: none (then a
 * player heard on the network, if one is master) */
static deck_t *master_deck(const deck_t *not)
{
    int i, pass;
    if (lk_view.local_master)
        for (i = 0; i < dk.ndecks; i++)
            if (dk.deck[i].number == lk_view.local_master && dk.deck[i].rekordbox_id)
                return &dk.deck[i];
    for (i = 0; i < LK_PEERS; i++)
        if (lk_view.peer[i].number && lk_view.peer[i].master && lk_view.peer[i].bpm > 0)
            return 0;                    /* (another player is master: its BPM, master_bpm) */
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < dk.ndecks; i++) {
            deck_t *x = &dk.deck[i];
            if (x != not && x->rekordbox_id && !x->synced && (pass || x->playing))
                return x;
        }
    return 0;
}

static double master_bpm(const deck_t *not)   /* the tempo master's BPM: one of ours, or one heard; 0 none */
{
    deck_t *md = master_deck(not);
    int i;
    if (md) {                            /* (a nudge on it: its tempo before the nudge; the one in sync stays put) */
        double b = effective_bpm(md, deck_position(md, now_s()));
        int k = (int)(md - dk.deck);
        if (k >= 0 && k < LK_DECKS && ui.nudge[k])
            b = b / (1 + md->pitch / 100) * (1 + ui.nudge_base[k] / 100);
        return b;
    }
    for (i = 0; i < LK_PEERS; i++)
        if (lk_view.peer[i].number && lk_view.peer[i].master && lk_view.peer[i].bpm > 0)
            return lk_view.peer[i].bpm;
    return 0;
}

/* where pos is between its grid's beats: 0..1 of the beat, and the beat's length (ms of the track); 0 no grid */
static int beat_phase(const deck_t *d, double pos, double *ph, double *len)
{
    const grid_t *g = &d->track.grid;
    int32_t i = grid_index_at(g, pos);
    double t0, t1;
    if (g->n < 2 || i < 0 || (uint32_t)i + 1u >= g->n)
        return 0;
    t0 = (double)grid_time(g, (uint32_t)i);
    t1 = (double)grid_time(g, (uint32_t)i + 1u);
    if (t1 <= t0)
        return 0;
    *len = t1 - t0;
    *ph = (pos - t0) / *len;
    return 1;
}

static uint8_t sync_align[LK_DECKS];     /* a deck's beats to be put on the master's (sync on, play) */
static void sync_beats(deck_t *d, deck_t *md)   /* d's beat moved under md's (at most half a beat either way) */
{
    double t = now_s(), pd = deck_position(d, t), pm = deck_position(md, t), phd, phm, ld, lm, diff;
    if (!beat_phase(d, pd, &phd, &ld) || !beat_phase(md, pm, &phm, &lm))
        return;
    diff = phm - phd;
    while (diff > 0.5)
        diff -= 1;
    while (diff < -0.5)
        diff += 1;
    if (diff > 0.01 || diff < -0.01) {
        deck_seek(d, pd + diff * ld, t);
        publish();
    }
}

static void sync_step(void)              /* decks in sync follow the master's tempo, and its beats when they start */
{
    static uint8_t was_playing[LK_DECKS];
    int i;
    for (i = 0; i < dk.ndecks && i < LK_DECKS; i++) {
        deck_t *d = &dk.deck[i], *md;
        double m, own, best = 0, p;
        int k, found = 0;
        if (lk_view.sync_cmd[i]) {
            d->synced = lk_view.sync_cmd[i] > 0;
            lk_view.sync_cmd[i] = 0;
            sync_align[i] = d->synced;
            publish();
        }
        if (d->playing && !was_playing[i])
            sync_align[i] = 1;           /* (a synced deck started: on the master's beat) */
        was_playing[i] = (uint8_t)d->playing;
        if (!d->synced || !d->rekordbox_id || ui.nudge[i] || d->number == lk_view.local_master)
            continue;                    /* (a nudge on a deck in sync moves its phase; sync takes it back after) */
        md = master_deck(d);
        m = master_bpm(d);
        own = effective_bpm(d, deck_position(d, now_s())) / (1 + d->pitch / 100);
        if (m <= 0 || own <= 0)
            continue;
        for (k = 0; k < 3; k++) {        /* the same tempo, or half / double (87 with 174), the nearest */
            double r = k == 0 ? m / own : k == 1 ? m / (2 * own) : 2 * m / own;
            double q = (double)djl_round((r - 1) * 10000) / 100;
            if (!found || (q < 0 ? -q : q) < (best < 0 ? -best : best))
                best = q, found = 1;
        }
        p = best;
        if (p < -100 || p > 100)
            continue;
        if (p < -RANGE[d->pitch_range & 3u] || p > RANGE[d->pitch_range & 3u]) {   /* past the range: widened */
            int r = d->pitch_range & 3u;
            while (r < 3 && (p < -RANGE[r] || p > RANGE[r]))
                r++;
            d->pitch_range = (uint8_t)r;
            app_say("SYNC: PITCH RANGE", r == 3 ? "WIDE" : r == 2 ? "+-16%" : "+-10%");
        }
        if (p != d->pitch)
            pitch_exact(d, p);
        if (sync_align[i] && d->playing) {   /* (once, at PLAY / CUE / SYNC: never later, mid-track) */
            sync_align[i] = 0;
            if (md && md->playing && best == (double)djl_round((m / own - 1) * 10000) / 100)
                sync_beats(d, md);       /* (the same tempo only: half / double keep their place) */
        }
    }
}

static void end_step(void)               /* a deck at the end of its track stops there */
{
    int i;
    double t = now_s();
    for (i = 0; i < dk.ndecks; i++) {
        deck_t *d = &dk.deck[i];
        if (d->playing && d->rekordbox_id && !d->looping && d->track.dur_s > 0 &&
            deck_position(d, t) >= d->track.dur_s * 1000.0) {
            deck_set_playing(d, 0, t);
            deck_seek(d, d->track.dur_s * 1000.0, t);
            publish();
        }
    }
}

/* ----------------------------------------------------------------- the click --- */
static volatile struct {
    uint32_t at_ms;                      /* the next beat, plat_ms (the render compares) */
    uint8_t armed, down;                 /* a click waits; it is a downbeat */
} clk;
static uint32_t clk_beat_gen, clk_beat_i;

static void click_plan(void)             /* main loop: the deck in focus's next beat, for the render */
{
    deck_t *d = focus();
    const grid_t *g = &d->track.grid;
    double t = now_s(), pos, rate, ahead;
    int32_t i;
    if (!set.click || !d->playing || d->reverse || g->n < 2) {
        clk.armed = 0;
        return;
    }
    pos = deck_position(d, t);
    i = grid_index_at(g, pos) + 1;
    if (i <= 0 || (uint32_t)i >= g->n)
        return;
    rate = 1 + d->pitch / 100;
    ahead = (grid_time(g, (uint32_t)i) - pos) / rate;
    if (ahead > 150 || (clk_beat_gen == d->gen && clk_beat_i == (uint32_t)i))
        return;                          /* (planned when it is near: a pitch change meanwhile is followed) */
    clk_beat_gen = d->gen;
    clk_beat_i = (uint32_t)i;
    clk.at_ms = plat_ms() + (uint32_t)(ahead < 0 ? 0 : ahead + 0.5);
    clk.down = grid_bar(g, (uint32_t)i) == 1;
    clk.armed = 1;
}

static volatile int32_t master_pk[2];    /* the output's peaks since the screen last took them (24-bit scale) */
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12)
{
    static int32_t amp, phase, step;
    uint32_t i, start = n;
    const int32_t top = (1 << 22) - 1;
    if (clk.armed) {
        int32_t dt = (int32_t)(clk.at_ms - plat_ms());
        if (dt < (int32_t)(n * 1000u / 44100u)) {
            start = dt <= 0 ? 0 : (uint32_t)dt * 441u / 10u;
            clk.armed = 0;
        }
    }
    for (i = 0; i < n; i++) {
        int32_t s;
        if (i == start) {
            amp = 1 << 15;
            phase = 0;
            step = clk.down ? 1600 * 65536 / 44100 : 1100 * 65536 / 44100;   /* (cycles in 16 bits a sample) */
        }
        s = amp ? ((phase & 0x8000) ? amp : -amp) : 0;   /* a square blip, falling away in ~15 ms */
        phase = (phase + step) & 0xFFFF;
        amp -= amp >> 7;
        if (amp < 64)
            amp = 0;
        s = ((s * 3 >> 1) * (int32_t)master_q12) >> 6;   /* s * 96 * master >> 12 in 32 bits (no 64-bit
                                                          * multiply in the render: bsp docs/CPU.md); ~ -9 dB full scale */
        lr[2 * i] = lr[2 * i + 1] = s;
    }
    au_render(lr, n, master_q12);        /* the decks' sound, added */
    for (i = 0; i < 2u * n; i++) {
        int32_t a = lr[i] < 0 ? -lr[i] : lr[i];
        if (a > master_pk[i & 1u])       /* (the master meter's peaks, before the clip) */
            master_pk[i & 1u] = a;
        lr[i] = lr[i] > top ? top : lr[i] < -top ? -top : lr[i];
    }
}
void app_yield(void) { au_yield(); }
void app_panic(void) { clk.armed = 0; }

/* --------------------------------------------------------------- input --- */
/* the settings page's rows (draw_set) */
enum { SR_PLAYERS, SR_FIRST, SR_CLICK, SR_JUMP, SR_FXMIX, SR_SPLIT, SR_WIFI, SR_SOURCE, SET_ROWS };
static int8_t src_pick = -1;          /* MUSIC FROM turned, not yet applied (SAVE): 1 USB drives, 0 the computer */
static void set_change(int row, int32_t e)
{
    switch (row) {
    case SR_PLAYERS:
    case SR_FIRST:
        if (row == SR_PLAYERS)
            set.ndecks = (uint8_t)clamp(set.ndecks + e, 1, LK_DECKS);
        else
            set.first = (uint8_t)clamp(set.first + e, 1, 7 - set.ndecks);
        set.first = (uint8_t)clamp(set.first, 1, 7 - set.ndecks);
        decks_setup();
        ui.full = 1;
        break;
    case SR_CLICK:
        set.click = !set.click;
        break;
    case SR_JUMP:
        set.jump = (uint8_t)clamp(set.jump + e, 0, (int32_t)sizeof JUMPS - 1);
        break;
    case SR_FXMIX:
        set.fxwet = (uint8_t)clamp(set.fxwet + 5 * e, 0, 100);
        fx_wet = set.fxwet * 4096 / 100;
        break;
    case SR_SPLIT:
        set.split = (uint8_t)clamp(set.split + e, 0, 2);
        mx_split = set.split;
        break;
    case SR_WIFI:
        ui.net_pick = clamp(ui.net_pick + e, 0, 15);
        while (ui.net_pick > 0 && !plat_wifi_found(ui.net_pick, 0, 0, 0))
            ui.net_pick--;
        break;
    case SR_SOURCE:                      /* only picked here: SAVE applies it (it may restart the FM-1) */
        src_pick = (int8_t)(e > 0);
        if (src_pick == (int8_t)set.drives)
            src_pick = -1;
        break;
    }
    if (row != SR_WIFI && row != SR_SOURCE)
        set_save();
    ui.redraw = 1;
}

/* MUSIC FROM (the settings, SAVE): the USB port to drives, or back to the computer (by a restart: switched back at
 * run time, the computer saw the FM-1 but its USB-MIDI stayed silent). Was SEQ: pressed by chance, it restarted */
static void usb_drives(int on);
static void source_apply(void)
{
    if (src_pick < 0 || src_pick == (int8_t)set.drives)
        return;
    set.drives = (uint8_t)src_pick;
    src_pick = -1;
#ifndef PLAT_HOST
    if (!set.drives) {                   /* the computer until the next start (the drives after it) */
        set.drives = DRIVES_PC_ONCE;
        set_save();
        app_say("USB", "TO THE COMPUTER UNTIL OFF");
        plat_restart();
    }
#endif
    set_save();
    usb_drives(set.drives);
    app_say("MUSIC FROM", set.drives ? "USB DRIVES" : "THE COMPUTER");
}

static void page(int p)
{
    ui.page = p;
    ui.full = ui.redraw = 1;
    ui.typing = 0;
}

static void usb_drives(int on)
{
    plat_usb_host(on);
#ifdef PLAT_HOST
    usb_host_on = on;
#endif
    lib_close();                         /* (the other source from here: a hub's drive, or the computer's) */
    app_say("USB", on ? "DRIVES (HUB)" : "COMPUTER");
}

static void net_join(void)
{
    char ssid[33];
    int sec = 0;
    if (!plat_wifi_found(ui.net_pick, ssid, 0, &sec)) {
        app_say("NO NETWORK", "SEL LOOKS");
        return;
    }
    if (sec && !plat_wifi_kept(ssid)) {  /* its password, typed here */
        strcpy(ui.ssid, ssid);
        ui.pass_n = 0;
        ui.pass[0] = 0;
        ui.ch = 'a';
        ui.typing = 1;
        ui.full = ui.redraw = 1;
        return;
    }
    app_say("JOINING", plat_wifi_join(ssid, 0) == 0 ? ssid : "NOT NOW");
}

static void type_input(uint32_t down, int32_t e)
{
    if (e) {
        ui.ch += e;
        while (ui.ch > 126)
            ui.ch -= 95;
        while (ui.ch < 32)
            ui.ch += 95;
        ui.redraw = 1;
    }
    if (down >> B_OCTUP & 1u && ui.pass_n < 63) {   /* this character, then the next */
        ui.pass[ui.pass_n++] = (char)ui.ch;
        ui.pass[ui.pass_n] = 0;
        ui.redraw = 1;
    }
    if (down >> B_OCTDN & 1u && ui.pass_n > 0) {
        ui.ch = ui.pass[--ui.pass_n];
        ui.pass[ui.pass_n] = 0;
        ui.redraw = 1;
    }
    if (down >> B_SAVE & 1u) {
        ui.typing = 0;
        ui.full = 1;
        app_say("JOINING", plat_wifi_join(ui.ssid, ui.pass) == 0 ? ui.ssid : "NOT NOW");
        memset(ui.pass, 0, sizeof ui.pass);
    }
    if (down >> B_HOME & 1u) {
        ui.typing = 0;
        ui.full = ui.redraw = 1;
        memset(ui.pass, 0, sizeof ui.pass);
    }
}

static int at_end(const deck_t *d)      /* stopped at the track's end (end_step) */
{
    return !d->playing && d->track.dur_s > 0 && deck_position(d, now_s()) >= d->track.dur_s * 1000.0 - 1;
}

static void to_cue(deck_t *d)            /* back to the cue point (none: the start) */
{
    deck_seek(d, d->has_cue_point ? d->cue_point_ms : 0, now_s());
}

static void cue_down(deck_t *d)          /* CUE: playing, back to the cue point stopped; paused, the cue point here and
                                          * the deck playing from it while CUE is held */
{
    if (!d->rekordbox_id)
        return;
    if (d->playing && !d->cue_playing) {
        cue(d);
        return;
    }
    if (at_end(d)) {                     /* the track over: back to the cue point (not a new one at the end) */
        to_cue(d);
        publish();
        return;
    }
    cue(d);
    deck_set_playing(d, 1, now_s());
    d->cue_playing = 1;
    publish();
}

static void cue_up(deck_t *d)            /* CUE let go: back to the cue point, stopped (unless PLAY took it on) */
{
    double t = now_s();
    if (!d->cue_playing)
        return;
    d->cue_playing = 0;
    deck_set_playing(d, 0, t);
    deck_seek(d, d->has_cue_point ? d->cue_point_ms : 0, t);
    publish();
}

/* HOT CUE mode (ARP), keys A .. E of a deck's octave, hot cues 1 .. 8: one set, the deck goes there playing; none,
 * it is set here (on the beat, playing); with REC held, cleared. rekordbox's A .. C come with the track (anlz.c) */
static void hot_key(deck_t *d, int n, int clear)
{
    char t[16];
    double now = now_s();
    if (!d->rekordbox_id)
        return;
    put_int(sput(t, "HOT CUE "), n + 1);
    if (clear) {
        d->track.hot_set &= (uint8_t)~(1u << n);
        app_say(t, "CLEARED");
    } else if (d->track.hot_set >> n & 1u) {
        d->cue_playing = 0;
        deck_seek(d, d->track.hot[n], now);
        if (!d->playing)
            deck_set_playing(d, 1, now);
        publish();
    } else {
        double pos = deck_position(d, now);
        if (d->playing)
            pos = snap_beat(d, pos);
        d->track.hot[n] = (uint32_t)(pos < 0 ? 0 : pos);
        d->track.hot_set |= (uint8_t)(1u << n);
        app_say(t, "SET HERE");
    }
    ui.redraw = 1;
}

static void play_key(deck_t *d)          /* PLAY: play / pause; while CUE is held, the deck keeps playing after it */
{
    if (!d->rekordbox_id)
        return;
    if (d->cue_playing)
        d->cue_playing = 0;
    else {
        if (at_end(d))                   /* the track over: again from the cue point */
            to_cue(d);
        deck_set_playing(d, !d->playing, now_s());
    }   /* (on air: its channel heard, mixer.c) */
    publish();
}

static void nudge(int k, int dir)        /* the nudge keys held: the pitch NUDGE_PCT away, back when let go */
{
    deck_t *d = &dk.deck[k];
    if (dir == ui.nudge[k])
        return;
    if (!ui.nudge[k])
        ui.nudge_base[k] = d->pitch;
    ui.nudge[k] = (int8_t)dir;
    deck_set_pitch(d, ui.nudge_base[k] + dir * NUDGE_PCT, now_s());
    publish();
}

static void load_pick(int k)             /* OCT- / OCT+: the track picked in BROWSE into deck 1 / 2 */
{
    deck_t *d = &dk.deck[k];
    int r = lib_pick_row();
    char who[8] = "DECK 1";
    who[5] = (char)('1' + k);
    if (r < 0) {
        app_say(who, "NO TRACK PICKED (HOME)");
        return;
    }
    if (d->playing && d->on_air) {       /* (not the track heard) */
        app_say(who, "ON AIR: STOP IT FIRST");
        return;
    }
    if (ui.nudge[k]) {
        d->pitch = ui.nudge_base[k];
        ui.nudge[k] = 0;
    }
    d->cue_playing = 0;
    app_say(load_track(d, lib.vis[r].id) ? "NOT LOADED" : who, lib.vis[r].title);
    dk.focus = d->number;
    ui.redraw = 1;
}

static void mx_knobs(int ch, int32_t hi, int32_t mid, int32_t low, int32_t filt, int32_t fader);
static void mx_xfade(int32_t e);
static void input(void)
{
    uint32_t btn = plat_buttons(), down = btn & ~ui.btn, up = ui.btn & ~btn, keys = plat_keys(),
             kdown = keys & ~ui.keys, kup = ui.keys & ~keys;
    int32_t e_sel = plat_enc(EN_SELECT), e_algo = plat_enc(EN_ALGO), e_pre = plat_enc(EN_PRESET);
    int32_t k1 = plat_enc(EN_K1), k2 = plat_enc(EN_K2), k3 = plat_enc(EN_K3), k4 = plat_enc(EN_K4);
    deck_t *d = focus();
    int i;
    ui.btn = btn;
    ui.keys = keys;
    if (ui.typing) {
        type_input(down, e_sel);
        return;
    }
    if (down >> B_HOME & 1u)             /* HOME: the decks and the mixer; again: BROWSE, and back */
        page(ui.page == PG_DECKS ? PG_BROWSE : PG_DECKS);
    if (down >> B_FX & 1u)               /* FX: the keys effects or the deck's again (at its release); held + ALGO: the
                                          * effects' mix */
        ui.fx_used = 0;
    if (btn >> B_FX & 1u && e_algo) {
        char t[8];
        set.fxwet = (uint8_t)clamp(set.fxwet + 5 * e_algo, 0, 100);
        fx_wet = set.fxwet * 4096 / 100;
        sput(put_int(t, set.fxwet), "%");
        app_say("FX MIX", t);
        ui.fx_used = 1;
        e_algo = 0;
    }
    if (up >> B_FX & 1u) {
        if (ui.fx_used)
            set_save();
        else {
            ui.fx = !ui.fx;
            if (!ui.fx)
                fx_all_off();
            else
                ui.hot = 0;
            app_say("FX", ui.fx ? "THE KEYS ARE EFFECTS" : "THE KEYS ARE THE DECK");
        }
    }
    if (down >> B_GLO & 1u)              /* GLO: SETTINGS; again: the diagnostics, and back */
        page(ui.page == PG_NET ? PG_DIAG : PG_NET);
    for (i = 0; i < dk.ndecks && i < 2; i++) {   /* the keys: an octave a deck */
        deck_t *x = &dk.deck[i];
        uint32_t kd = kdown >> (12 * i) & 0xFFFu, ku = kup >> (12 * i) & 0xFFFu, kh = keys >> (12 * i) & 0xFFFu;
        if (kd && dk.focus != x->number) {   /* (touched: in focus, for the knobs) */
            dk.focus = x->number;
            publish();
            ui.redraw = 1;
        }
        if (ui.fx) {                     /* FX mode: the octave's keys are its deck's effects */
            fx_keys(x, i, kd, ku, kh);
            continue;
        }
        if (ui.hot) {                    /* HOT CUE mode: F, G, A, B stay (CUE, PLAY, the nudge / fine search);
                                          * the other eight are hot cues 1 .. 8 */
            int n;
            for (n = 0; n < 8; n++)
                if (kd >> HOTKEY[n] & 1u) {
                    hot_key(x, n, btn >> B_REC & 1u);
                    ui.rec_used = 1;
                }
            kd &= HOT_KEEP, ku &= HOT_KEEP, kh &= HOT_KEEP;
        }
        if (kd >> K_CUE & 1u)
            cue_down(x);
        if (ku >> K_CUE & 1u)
            cue_up(x);
        if (kd >> K_PLAY & 1u)
            play_key(x);
        if (kd >> K_LOOP_IN & 1u)
            loop_in(x);
        if (kd >> K_LOOP_OUT & 1u)
            loop_out(x);
        if (kd >> K_RELOOP & 1u)
            reloop(x);
        if (kd >> K_LOOP_HALF & 1u)
            loop_resize(x, -1);
        if (kd >> K_LOOP_DOUBLE & 1u)
            loop_resize(x, 1);
        if (kd >> K_BEAT_LOOP & 1u)
            beat_loop(x, 4);
        if (kd >> K_JUMP_BACK & 1u)
            beat_jump(x, -1);
        if (kd >> K_JUMP_FWD & 1u)
            beat_jump(x, 1);
        if (x->rekordbox_id && !x->playing && !x->cue_playing && !ui.nudge[i]) {
            /* paused: the nudge keys search finely (to put a cue or a hot cue in its place): a touch 10 ms; held,
             * on at half speed, after 1.5 s at twice */
            static uint32_t fs_t0[2], fs_at[2];
            uint32_t now = plat_ms();
            int dir = (kh >> K_NUDGE_UP & 1u) - (kh >> K_NUDGE_DN & 1u);
            double step = 0;
            if (kd & (1u << K_NUDGE_UP | 1u << K_NUDGE_DN)) {
                fs_t0[i] = fs_at[i] = now;
                step = 10;
            } else if (dir && now - fs_t0[i] > 350u)
                step = (double)(now - fs_at[i]) * (now - fs_t0[i] > 1500u ? 2.0 : 0.5);
            if (dir)
                fs_at[i] = now;
            if (dir && step > 0) {
                double t = now_s(), pos = deck_position(x, t) + dir * step, end = x->track.dur_s * 1000.0;
                deck_seek(x, pos < 0 ? 0 : end > 0 && pos > end ? end : pos, t);
                publish();
                ui.redraw = 1;
            }
        } else if (x->rekordbox_id && (kh >> K_NUDGE_DN & 1u) != (kh >> K_NUDGE_UP & 1u))
            nudge(i, kh >> K_NUDGE_UP & 1u ? 1 : -1);
        else if (ui.nudge[i]) {          /* let go (or both held): the pitch back */
            ui.nudge[i] = 0;
            deck_set_pitch(x, ui.nudge_base[i], now_s());
            publish();
        }
    }
    d = focus();
    /* (PLAY: nothing yet; play and cue are the keys') */
    if (down >> B_REC & 1u)              /* REC: a memory point here (at its release; held + a hot cue key: cleared) */
        ui.rec_used = 0;
    if (up >> B_REC & 1u && !ui.rec_used)
        memory_add(d);
    for (i = 0; i < 2 && i < dk.ndecks; i++)   /* OCT- / OCT+: in BROWSE the track picked into deck 1 / 2; elsewhere
                                                 * deck 1 / 2 in focus */
        if (down >> (i ? B_OCTUP : B_OCTDN) & 1u) {
            if (ui.page == PG_BROWSE)
                load_pick(i);
            else if (dk.focus != dk.deck[i].number) {
                dk.focus = dk.deck[i].number;
                publish();
                ui.redraw = 1;
            }
        }
    d = focus();
    if (kdown >> K_MEM_PREV & 1u)        /* the keys after deck 2's octave: the memory points, on the deck in focus */
        memory_point(d, -1);
    if (kdown >> K_MEM_NEXT & 1u)
        memory_point(d, 1);
    if (kdown >> K_MEM_SET & 1u)
        memory_add(d);
    if (down >> B_ARP & 1u) {            /* ARP: HOT CUE mode, the keys A .. E hot cues 1 .. 8 */
        ui.hot = !ui.hot;
        if (ui.hot && ui.fx) {
            ui.fx = 0;
            fx_all_off();
        }
        app_say("HOT CUES", ui.hot ? "8 KEYS: CUES 1-8" : "OFF: THE KEYS ARE THE DECK");
    }
    if (down >> B_EDIT & 1u && ui.page == PG_DECKS) {   /* EDIT: the deck in focus in the cue side (the headphones)
                                                         * of a split output, before its fader */
        int k = clamp(dk.focus - set.first, 0, AU_VOICES - 1);
        if (!set.split)
            app_say("CUE", "NEEDS OUTPUT: SPLIT (GLO)");
        else {
            mxc[k].cue = !mxc[k].cue;
            app_say("CUE", mxc[k].cue ? "ON: IN THE HEADPHONES" : "OFF");
        }
        ui.redraw = 1;
    }
    if (down >> B_LFO & 1u) {            /* LFO: the deck in focus asks to be tempo master */
        lk_request_master(d->number);
        app_say("MASTER", "ASKED");
    }
    switch (ui.page) {
    case PG_DECKS: {                     /* the decks and the mixer at once: the knobs on the deck in focus */
        int ch = (int)(d - dk.deck);
        if (down >> B_SEL & 1u) {        /* SEL: the deck in focus synced (its tempo and beat to the master's) */
            d->synced = !d->synced;
            if (ch >= 0 && ch < LK_DECKS)
                sync_align[ch] = d->synced;
            publish();
            app_say("SYNC", !d->synced ? "OFF" : d->number == lk_view.local_master ? "ON (THIS DECK IS MASTER)"
                                         : master_bpm(d) > 0 ? "ON" : "ON: NO OTHER DECK LOADED");
        }
        if (down >> B_ENV & 1u)
            ui.env_used = 0;
        if (e_sel && btn >> B_ENV & 1u) {   /* ENV held + SELECT: the pitch range */
            pitch_range(d, e_sel > 0 ? 1 : -1);
            ui.env_used = 1;
            e_sel = 0;
        }
        if (up >> B_ENV & 1u && !ui.env_used && d->rekordbox_id) {   /* ENV alone: master tempo (the key kept whatever
                                                                       * the pitch) */
            d->master_tempo = !d->master_tempo;
            publish();
            app_say("MASTER TEMPO", d->master_tempo ? "ON" : "OFF");
        }
        if ((e_sel || down >> B_SEQ & 1u) && ui.nudge[ch]) {
            ui.nudge[ch] = 0;            /* (the pitch moved during a nudge: from its own value; still held, the nudge
                                          * comes back next frame from the new one) */
            deck_set_pitch(d, ui.nudge_base[ch], now_s());
        }
        if ((e_sel || down >> B_SEQ & 1u) && d->synced && d->number != lk_view.local_master) {
            d->synced = 0;               /* (sync holds the pitch: moved by hand, sync lets go) */
            publish();
            app_say("SYNC", "OFF: PITCH BY HAND");
        }
        if (e_sel) {                     /* SELECT: the pitch, the range's fine steps; turned fast, its coarse ones */
            uint32_t now = plat_ms();
            int fast = e_sel > 1 || e_sel < -1 || now - ui.sel_ms < 30u;
            ui.sel_ms = now;
            {
                int32_t r = RANGE[d->pitch_range & 3u];
                if ((e_sel > 0 && d->pitch >= r) || (e_sel < 0 && d->pitch <= -r))
                    app_say(r == 100 ? "PITCH: AT ITS END" : "PITCH: END OF THE RANGE",
                            r == 100 ? "" : "ENV HELD + SELECT: WIDER");   /* (at +-6 %: the pitch stopped there) */
                else
                    set_pitch(d, d->pitch + e_sel * (fast ? RANGE_COARSE : RANGE_FINE)[d->pitch_range & 3u] / 100.0);
            }
        }
        if (down >> B_SEQ & 1u)          /* SEQ: the pitch back to 0 */
            set_pitch(d, 0);
        if (ch < 2)                      /* K1 HI, K2 MID, K3 LOW, K4 the filter, PRESET the fader; ALGO the crossfader */
            mx_knobs(ch, k1, k2, k3, k4, e_pre);
        mx_xfade(e_algo);
        break;
    }
    case PG_BROWSE:
        if (e_sel && lib_count()) {
            lib.pick = clamp(lib.pick + e_sel, 0, (int32_t)lib_count() - 1);
            ui.redraw = 1;
        }
        if (e_pre && lib.state == LIB_READY) {
            int s = lib.src + (e_pre > 0 ? 1 : -1);
            if (s >= 0)
                lib_source(s);
            ui.full = ui.redraw = 1;
        }
        if (down >> B_SEL & 1u && lib.state == LIB_READY) {   /* SEL: the order, LIST -> ARTIST -> BPM */
            static const char *const SN[] = {"LIST ORDER", "BY ARTIST", "BY BPM"};
            lib.sort = (lib.sort + 1) % 3;
            app_say("SORT", "SORTING...");
            ui.full = 1;
            draw_header();               /* (said before the seconds it may take) */
            lib_sort_apply();
            lib.pick = 0;
            app_say("SORT", SN[lib.sort]);
            ui.full = ui.redraw = 1;
        }
        if (down >> B_SAVE & 1u && lib_count()) {
            int r = lib_pick_row();
            if (r >= 0) {
                int rc = load_track(d, lib.vis[r].id);
                app_say(rc ? "NOT LOADED" : "LOADED", lib.vis[r].title);
            }
        }
        break;
    case PG_NET:                         /* SETTINGS: SELECT the row, PRESET its value; SEL looks for networks, SAVE
                                          * joins the one picked */
        if (e_sel)
            ui.set_row = clamp(ui.set_row + e_sel, 0, SET_ROWS - 1);
        if (down >> B_SEL & 1u)
            app_say("WIFI", plat_wifi_scan() == 0 ? "LOOKING" : wifi_parked ? "OFF: TURN THE FM-1 OFF AND ON" : "NOT ON");
        if (down >> B_SAVE & 1u) {
            if (ui.set_row == SR_SOURCE)
                source_apply();
            else
                net_join();
        }
        if (e_pre)
            set_change(ui.set_row, e_pre);
        break;
    case PG_DIAG:                        /* the diagnostics: SEL counts again from now */
        if (down >> B_SEL & 1u) {
            dg_reset();
            app_say("DIAG", "COUNTING FROM NOW");
        }
        break;
    }
    if (btn || keys || down || k1 || k2 || k3 || k4 || e_algo || e_sel || e_pre)
        ui.redraw = 1;
}
void app_input_only(void) { input(); }

/* ------------------------------------------------------------------ the screen --- */
#define C_RED RGB(232, 76, 60)
#define C_GREEN RGB(80, 220, 120)
#define C_ORANGE RGB(255, 150, 40)
/* the DJ colors: deck 1 blue, deck 2 pink (dim: a deck not in focus), purple the master, green playing */
#define C_D1 RGB(40, 150, 255)
#define C_D2 RGB(255, 70, 180)
#define C_D1_DIM RGB(22, 70, 130)
#define C_D2_DIM RGB(130, 36, 92)
#define C_PURPLE RGB(170, 100, 255)
#define C_MEM RGB(240, 40, 40)
static uint16_t deck_col(int i, int lit) { return i ? (lit ? C_D2 : C_D2_DIM) : (lit ? C_D1 : C_D1_DIM); }


static void strip(int32_t y, int32_t h) { cv_begin(240, (uint32_t)h, C_BLACK); (void)y; }

/* the master out, L over R, from x to the right edge: green, amber from -6 dB, red at the top (the output clipped);
 * the peak held a moment; "FX" before it in FX mode */
static void master_meter(int32_t x, int fx)
{
    static int32_t hold[2], held_ms[2], lev[2];
    int s;
    uint32_t now = plat_ms();
    if (fx)
        x = cv_text(x, 4, &FONT_XS, "FX", C_ORANGE) + 6;
    cv_text(x, 4, &FONT_XS, "OUT", C_DIM);
    x += text_w(&FONT_XS, "OUT") + 5;
    for (s = 0; s < 2; s++) {
        int32_t pk = master_pk[s], w = 234 - x, db, len, y = 5 + s * 7;
        master_pk[s] = 0;
        /* the level in dB below full scale (2^22), on a -48 .. 0 dB bar */
        db = -48;
        if (pk > 0) {
            int32_t v = pk;
            db = 0;
            while (v < (1 << 22) && db > -48)
                v += (v >> 4) + (v >> 5), db--;   /* (x 1.094 a step: 0.8 dB; the bar's dB a little wide) */
        }
        len = (db + 48) * w / 48;
        lev[s] = len > lev[s] ? len : lev[s] - (lev[s] - len + 3) / 4;   /* (falls back gently) */
        if (lev[s] >= hold[s] || now - (uint32_t)held_ms[s] > 800u)
            hold[s] = lev[s], held_ms[s] = (int32_t)now;
        cv_rect(x, y, w, 5, C_LINE);
        {
            int32_t g = 42 * w / 48, a = 48 * w / 48 - 1;   /* -6 dB, the top */
            int32_t l = lev[s];
            cv_rect(x, y, l < g ? l : g, 5, C_GREEN);
            if (l > g)
                cv_rect(x + g, y, (l < a ? l : a) - g, 5, C_ORANGE);
            if (l >= a)
                cv_rect(x + a, y, 1, 5, C_RED);
        }
        if (hold[s] > 1)
            cv_rect(x + hold[s] - 1, y, 2, 5, hold[s] >= 48 * w / 48 - 1 ? C_RED : C_WHITE);
    }
}

static void strip_done(void)             /* (the header's line and blit) */
{
    cv_rect(0, 21, 240, 1, C_LINE);
    cv_blit(0, 0);
}

static void draw_header(void)
{
    char t[40], *q;
    uint32_t ip = plat_wifi_ip();
    static const char *const PG[] = {"DECKS", "BROWSE", "SETTINGS", "DIAG"};
    int st = plat_wifi_state();
    strip(0, 22);
    if (plat_ms() < ui.msg_until) {
        int32_t x = cv_text(6, 3, &FONT_B, ui.msg[0], C_WHITE);
        cv_text(x + 6, 3, &FONT_XS, ui.msg[1], C_HI);
    } else {
        int32_t x = cv_text(6, 3, &FONT_B, "DJ-FM", C_D1);
        x = cv_text(x + 5, 3, &FONT_B, "1500", C_D2);
        if (ui.page == PG_DECKS) {       /* the decks: the master out's meter where the page's name would be */
            master_meter(x + 8, ui.fx);
            strip_done();
            return;
        }
        cv_text(x + 8, 4, &FONT_XS, PG[ui.page], C_GRAY);
        q = t;
        if (ip) {
            int i;
            for (i = 0; i < 4; i++) {
                q = put_int(q, (int32_t)(ip >> (8 * i) & 255u));
                if (i < 3)
                    q = sput(q, ".");
            }
        } else
            sput(q, st == WIFI_OFF ? "WIFI OFF" : st == WIFI_FAILED ? "NO WIFI" : "WIFI...");
        cv_text(234 - text_w(&FONT_XS, t), 4, &FONT_XS, t, ip ? C_HI : C_DIM);
    }
    cv_rect(0, 21, 240, 1, C_LINE);
    cv_blit(0, 0);
}

/* a deck: 64 rows, two strips. The first (24): its number (its color when in focus), title, the time left; the pitch,
 * MST / SYNC, MT, the loop, the range, the next memory point (or the end) counted down in bars, the BPM. The second
 * (40): the scrolling color waveform (4 s, the playhead in the middle, the grid's beats ticked, the bars' first longer,
 * the loop green, the cue point orange, memory points red) and under it the whole track's preview. The left edge lights
 * with the beat while the deck is on air. */
#define DK_INFO 26
#define DK_WAVE 38
#define SW_X 4                           /* the scrolling waveform: x 4..239, the playhead at SW_C; rows 0..25 */
#define SW_W 236
#define SW_C 122
#define SW_H 25
#define WV_X 4                           /* the preview: rows 28..38 */
#define WV_W 232
#define WV_Y 27
#define WV_H 10

static int32_t wv_x(const deck_t *d, double ms)
{
    return WV_X + clamp((int32_t)(ms / (d->track.dur_s * 1000.0) * WV_W), 0, WV_W - 1);
}

static void edge(const deck_t *d, int i, double frac, int32_t h)   /* the left edge: the beat, on air */
{
    if (d->rekordbox_id && d->on_air)
        cv_rect(0, 0, 3, h, deck_col(i, !d->playing || frac < 0.25));
}

/* the bars to the next memory point ahead (*what "MEM"), or else to the end ("END"); -1 none near (64 bars) */
static int32_t countdown(const deck_t *d, double pos, const char **what)
{
    double bpm = effective_bpm(d, pos), to = -1;
    int k;
    *what = "MEM";
    for (k = 0; k < d->track.ncues; k++)
        if (d->track.cues[k] > pos + 50) {
            to = d->track.cues[k];
            break;
        }
    if (to < 0) {
        to = d->track.dur_s * 1000.0;
        *what = "END";
    }
    if (bpm <= 0 || to <= pos)
        return -1;
    to = (to - pos) / (4 * 60000 / bpm);
    return to > 64 ? -1 : (int32_t)to + 1;
}

static uint32_t info_hash(const deck_t *d, int i)
{
    double pos = deck_position(d, now_s()), f;
    int b = bar_beat(d, pos, &f);
    return (uint32_t)(pos / 100) * 2654435761u ^ (uint32_t)b * 40503u ^ (uint32_t)(f < 0.25) << 30 ^ d->gen * 977u ^
           (uint32_t)(d->pitch * 100) ^ (uint32_t)d->playing << 1 ^ (uint32_t)d->synced << 2 ^
           (uint32_t)(dk.focus == d->number) << 3 ^ (uint32_t)(lk_view.local_master == d->number) << 4 ^
           (uint32_t)i << 20 ^ (uint32_t)d->on_air << 5 ^ (uint32_t)d->looping << 6 ^ (uint32_t)d->has_loop << 7 ^
           (uint32_t)d->loop_in << 8 ^ (uint32_t)d->master_tempo << 9 ^ (uint32_t)d->pitch_range << 10 ^
           (uint32_t)d->track.ncues << 12 ^ (uint32_t)au_state(i) << 24 ^ (uint32_t)lib.state << 27 ^
           (i < AU_VOICES ? (uint32_t)rl[i].div << 13 ^ (uint32_t)fxc[i].kind << 17 ^ (uint32_t)fxc[i].on << 19 ^
                                (uint32_t)ui.fxkey[i] << 21 ^ (uint32_t)(set.split && mxc[i].cue) << 31 : 0u);
}

static void deck_info(const deck_t *d, int i, int32_t y)
{
    char t[40], *q;
    double pos = deck_position(d, now_s()), f;
    int foc = dk.focus == d->number, mst = lk_view.local_master == d->number, b = bar_beat(d, pos, &f);
    int32_t x, n;
    const char *what;
    cv_begin(240, DK_INFO, C_BLACK);
    edge(d, i, f, DK_INFO);
    t[0] = (char)('0' + d->number), t[1] = 0;
    cv_text(8, 5, &FONT_B, t, foc ? deck_col(i, 1) : C_DIM);
    if (!d->rekordbox_id) {
        cv_text(24, 7, &FONT_XS, lib.state == LIB_READY ? (i ? "EMPTY: HOME, OCT+" : "EMPTY: HOME, OCT-") : "EMPTY",
                C_DIM);
        cv_blit(0, (uint32_t)y);
        return;
    }
    cv_text(24, 1, &FONT_XS, d->track.title, foc ? C_WHITE : C_GRAY);
    put_fix(t, (int32_t)djl_round(effective_bpm(d, pos) * 10), 1);   /* the BPM, top right */
    x = 236 - text_w(&FONT_B, t);
    cv_rect(x - 6, 0, 240 - (x - 6), 12, C_BLACK);
    cv_text(x, 0, &FONT_B, t, d->playing ? C_GREEN : C_GRAY);
    /* the second line: the pitch, then what is on, the countdown; the time left on the right (the last 30 s: pink,
     * blinking with the beat) */
    q = sput(t, d->pitch >= 0 ? "+" : "");
    sput(put_fix(q, (int32_t)djl_round(d->pitch * 100), 2), "%");
    x = cv_text(24, 13, &FONT_XS, t, d->pitch ? C_HI : C_DIM) + 6;
    if (mst)
        x = cv_text(x, 13, &FONT_XS, "MST", C_PURPLE) + 5;
    else if (d->synced)
        x = cv_text(x, 13, &FONT_XS, "SYNC", C_HI) + 5;
    if (d->master_tempo)
        x = cv_text(x, 13, &FONT_XS, "MT", C_HI) + 5;
    if (set.split && i < AU_VOICES && mxc[i].cue)
        x = cv_text(x, 13, &FONT_XS, "CUE", C_ORANGE) + 5;
    if (d->has_loop || d->loop_in) {
        q = sput(t, d->loop_in ? "IN" : "LOOP ");
        if (!d->loop_in)
            put_beats(q, loop_x8(d));
        x = cv_text(x, 13, &FONT_XS, t, d->looping ? C_GREEN : C_DIM) + 5;
    }
    if (i < AU_VOICES && (fx_tag(t, i), t[0]))
        x = cv_text(x, 13, &FONT_XS, t, rl[i].div || fxc[i].on ? C_ORANGE : C_DIM) + 5;
    if (d->pitch_range != RANGE_DEFAULT) {
        if (RANGE[d->pitch_range & 3u] == 100)
            sput(t, "WIDE");
        else
            sput(put_int(t, RANGE[d->pitch_range & 3u]), "%");
        x = cv_text(x, 13, &FONT_XS, t, C_AMB) + 5;
    }
    n = countdown(d, pos, &what);
    if (n > 0 && x < 140) {              /* MEM 8: the bars to it (the last 4: blinking with the beat) */
        q = sput(sput(t, what), " ");
        put_int(q, n);
        cv_text(x, 13, &FONT_XS, t, n <= 4 ? (b & 1 ? C_D2 : C_WHITE) : n <= 16 ? C_AMB : C_DIM);
    }
    if (d->track.dur_s > 0) {
        double left = d->track.dur_s * 1000.0 - pos;
        t[0] = '-';
        put_time(t + 1, (int32_t)(left > 0 ? left : 0));
        x = 236 - text_w(&FONT_XS, t);
        cv_rect(x - 6, 12, 240 - (x - 6), DK_INFO - 12, C_BLACK);
        cv_text(x, 13, &FONT_XS, t, left < 30000 ? (b & 1 ? C_D2 : C_WHITE) : C_GRAY);
    }
    cv_blit(0, (uint32_t)y);
}

static uint16_t sw_color(int32_t v, int played)   /* a PWV5 entry's color (3 bits each), the part played darker */
{
    uint32_t r = (uint32_t)v >> 13 & 7u, g = (uint32_t)v >> 10 & 7u, b = (uint32_t)v >> 7 & 7u, s = played ? 18u : 36u;
    return RGB(r * s, g * s, b * s);
}

static void deck_wave(const deck_t *d, int i, int32_t y)
{
    const scroll_t *s = &sc[i];
    const grid_t *g = &d->track.grid;
    double pos = deck_position(d, now_s()), f, ce = pos * 0.15, k = (double)SC_SPAN / SW_W, pxms = 0.15 / k;
    int32_t x, j, bi, ph;
    int have = s->id && s->id == d->rekordbox_id;
    uint32_t c;
    cv_begin(240, DK_WAVE, C_BLACK);
    edge(d, i, (bar_beat(d, pos, &f), f), DK_WAVE);
    if (!d->rekordbox_id) {
        cv_blit(0, (uint32_t)y);
        return;
    }
    bi = g->n ? grid_index_at(g, pos) : -1;
    for (j = bi - 10; g->n && j <= bi + 12; j++)   /* the bars' first beats: faint lines behind */
        if (j >= 0 && (uint32_t)j < g->n && grid_bar(g, (uint32_t)j) == 1) {
            x = SW_C + (int32_t)(((double)grid_time(g, (uint32_t)j) - pos) * pxms);
            if (x >= SW_X && x < 240)
                cv_rect(x, 0, 1, SW_H, C_LINE);
        }
    if (d->has_loop && !d->loop_in) {    /* the loop: a band behind */
        int32_t a = SW_C + (int32_t)((d->loop_start_ms - pos) * pxms), b = SW_C + (int32_t)((d->loop_end_ms - pos) * pxms);
        a = clamp(a, SW_X, 239), b = clamp(b, SW_X, 240);
        if (b > a)
            cv_rect(a, 0, b - a, 2, d->looping ? C_GREEN : C_DIM);
    }
    if (have)
        for (x = SW_X; x < 240; x++) {   /* each column the highest of its entries, in its color */
            int32_t e0 = (int32_t)(ce + (x - SW_C) * k), e1 = (int32_t)(ce + (x + 1 - SW_C) * k), e, v, best = -1;
            uint32_t h = 0;
            if (e1 <= e0)
                e1 = e0 + 1;
            for (e = e0; e < e1; e++)
                if ((v = sc_at(s, e)) >= 0 && ((uint32_t)v >> 2 & 31u) >= h)
                    h = (uint32_t)v >> 2 & 31u, best = v;
            if (best < 0)
                continue;
            h = (h * (SW_H / 2 - 1) + 15u) / 31u;
            if (h)
                cv_rect(x, SW_H / 2 - (int32_t)h, 1, 2 * (int32_t)h, sw_color(best, x < SW_C));
        }
    else
        cv_rect(SW_X, SW_H / 2, SW_W, 1, C_LINE);
    for (j = bi - 10; g->n && j <= bi + 12; j++)   /* the beats: ticks at the top and the bottom */
        if (j >= 0 && (uint32_t)j < g->n) {
            int one = grid_bar(g, (uint32_t)j) == 1;
            x = SW_C + (int32_t)(((double)grid_time(g, (uint32_t)j) - pos) * pxms);
            if (x < SW_X || x >= 240)
                continue;
            cv_rect(x, 0, 1, one ? 4 : 2, one ? C_WHITE : C_GRAY);
            cv_rect(x, SW_H - (one ? 4 : 2), 1, one ? 4 : 2, one ? C_WHITE : C_GRAY);
        }
    for (c = 0; c < d->track.ncues; c++) {   /* memory points: red, at the bottom */
        x = SW_C + (int32_t)((d->track.cues[c] - pos) * pxms);
        if (x >= SW_X + 2 && x < 238)
            cv_rect(x - 2, SW_H - 2, 5, 2, C_MEM), cv_rect(x - 1, SW_H - 4, 3, 2, C_MEM);
    }
    if (d->has_cue_point) {              /* the cue point: orange, at the top */
        x = SW_C + (int32_t)((d->cue_point_ms - pos) * pxms);
        if (x >= SW_X + 2 && x < 238)
            cv_rect(x - 2, 0, 5, 2, C_ORANGE), cv_rect(x - 1, 2, 3, 2, C_ORANGE), cv_rect(x, 4, 1, SW_H - 8, C_ORANGE);
    }
    cv_rect(SW_C - 1, 0, 3, SW_H, C_BLACK);   /* the playhead */
    cv_rect(SW_C, 0, 1, SW_H, C_WHITE);
    if (au_text(i)[0]) {                 /* the sound not playing yet, or not at all: why */
        cv_rect(SW_X + 4, 7, text_w(&FONT_XS, au_text(i)) + 6, 12, C_BLACK);
        cv_text(SW_X + 7, 8, &FONT_XS, au_text(i), au_state(i) == AU_FAILED ? C_ORANGE : C_GRAY);
    }
    /* the whole track (rekordbox's PWAV): what is left in the deck's color, played darker */
    ph = d->track.dur_s > 0 ? wv_x(d, pos) : WV_X;
    if (d->track.dur_s > 0 && wave_n[i] && wave[i]) {
        uint32_t n = wave_n[i];
        for (x = 0; x < WV_W; x++) {
            uint32_t c0 = (uint32_t)x * n / WV_W, c1 = (uint32_t)(x + 1) * n / WV_W, h = 0;
            if (c1 <= c0)
                c1 = c0 + 1u;
            for (c = c0; c < c1 && c < n; c++)
                if (wave[i][c] > h)
                    h = wave[i][c];
            h = (h * WV_H + 15u) / 31u;
            if (h)
                cv_rect(WV_X + x, WV_Y + WV_H - (int32_t)h, 1, (int32_t)h, WV_X + x < ph ? C_DIM : deck_col(i, 1));
        }
    } else if (d->track.dur_s > 0) {
        cv_rect(WV_X, WV_Y + WV_H - 2, WV_W, 2, C_LINE);
        cv_rect(WV_X, WV_Y + WV_H - 2, ph - WV_X, 2, deck_col(i, 1));
    }
    if (d->track.dur_s > 0) {
        if (d->has_loop || d->loop_in) {
            int32_t a = wv_x(d, d->loop_start_ms), b = d->loop_in ? a + 1 : wv_x(d, d->loop_end_ms) + 1;
            cv_rect(a, WV_Y - 1, b - a > 1 ? b - a : 2, 1, d->looping ? C_GREEN : C_DIM);
        }
        for (c = 0; c < d->track.ncues; c++)
            cv_rect(wv_x(d, d->track.cues[c]), WV_Y + WV_H - 3, 1, 3, C_MEM);
        if (d->has_cue_point)
            cv_rect(wv_x(d, d->cue_point_ms), WV_Y, 1, WV_H, C_ORANGE);
        cv_rect(ph, WV_Y - 1, 1, WV_H + 1, C_WHITE);
    }
    cv_rect(0, DK_WAVE - 1, 240, 1, C_LINE);
    cv_blit(0, (uint32_t)y);
}

static void footer(const char *a, const char *b)
{
    cv_begin(240, 24, C_BLACK);
    cv_text(6, 4, &FONT_XS, a, C_DIM);
    if (b)
        cv_text(234 - text_w(&FONT_XS, b), 4, &FONT_XS, b, C_DIM);
    cv_blit(0, 216);
}

#include "mixer.c"                       /* the mixer: its knobs, gains and screens */

static void draw_decks(void)             /* deck 1, the mixer, deck 2 (a third and more: not drawn) */
{
    static uint32_t h[2], wh[2];
    static const int32_t Y[2] = {22, 174};
    int i;
    for (i = 0; i < 2; i++) {
        if (i < dk.ndecks) {
            const deck_t *d = &dk.deck[i];
            uint32_t x = info_hash(d, i);
            if (x != h[i] || ui.full) {
                h[i] = x;
                deck_info(d, i, Y[i]);
            }
            x = (uint32_t)deck_position(d, now_s()) ^ d->gen * 977u ^ (uint32_t)d->cue_point_ms * 31u ^
                (uint32_t)(d->loop_start_ms + d->loop_end_ms * 3) * 7919u ^ (uint32_t)d->looping << 29 ^
                (uint32_t)d->track.ncues << 24 ^ (uint32_t)au_state(i) << 20 ^ (uint32_t)d->on_air << 30;
            if (x != wh[i] || sc_dirty || ui.full) {   /* (paused and nothing new: left as it is) */
                wh[i] = x;
                deck_wave(d, i, Y[i] + DK_INFO);
            }
        } else if (ui.full) {
            cv_begin(240, DK_INFO + DK_WAVE > 48 ? 48 : DK_INFO + DK_WAVE, C_BLACK);
            cv_blit(0, (uint32_t)Y[i]);
            cv_blit(0, (uint32_t)Y[i] + 16u);
        }
    }
    sc_dirty = 0;
    mx_draw(86);
}

static const char *usbh_text(void);
static const char *usbh_why(char *t);

static uint8_t lib_pending;              /* rows on the screen not read yet: drawn again soon */
static void draw_browse(void)
{
    char t[48];
    int r, read = 0;
    uint32_t n = lib_count(), top;
    cv_begin(240, 20, C_BLACK);
    if (lib.state == LIB_READY) {
        int p = lib.src ? lib_playlist(lib.src - 1) : -1;
        ascii(t, sizeof t, p >= 0 ? lib.db.pl[p].name : "ALL TRACKS");   /* (a playlist's name: UTF-8) */
        if (lib.sort && lib.ord) {
            t[26] = 0;
            sput(t + strlen(t), lib.sort == PDB_BY_BPM ? " / BPM" : " / ARTIST");
        }
        cv_text(6, 2, &FONT_XS, t, C_HI);
        sput(put_int(t, (int32_t)n), " TRACKS");
        cv_text(234 - text_w(&FONT_XS, t), 2, &FONT_XS, t, C_GRAY);
    } else
        cv_text(6, 2, &FONT_XS,
                lib.state == LIB_FAILED ? lib.why : lib.state == LIB_STARTING ? "READING THE DRIVE..."
                                                  : !set.drives ? "DRIVE FROM THE COMPUTER" : "PLUG A DRIVE INTO THE HUB",
                lib.state == LIB_FAILED ? C_RED : C_GRAY);
    cv_blit(0, 24);
    if (lib.state != LIB_READY) {        /* what the USB port and the drive are doing (the steps, for a drive that is
                                          * not seen) */
        char u[64], *q = sput(u, "USB: ");
        q = sput(q, usbh_text());
        cv_begin(240, 58, C_BLACK);
        cv_text(6, 2, &FONT_XS, u, C_AMB);
        cv_text(6, 20, &FONT_XS, drive_diag()[0] ? drive_diag() : "DRIVE: -", C_HI);
        cv_text(6, 38, &FONT_XS, usbh_why(u), C_GRAY);
        cv_blit(0, 46);
#ifndef PLAT_HOST
        if (uad.found) {                 /* a USB audio device seen: what it offers at full speed */
            int k;
            cv_begin(240, 58, C_BLACK);
            for (k = 0; k < 3; k++)
                cv_text(6, 2 + 18 * k, &FONT_XS, uad.line[k], k ? C_HI : C_GREEN);
            cv_blit(0, 106);
        }
        if (ud.n) {                      /* the hub's devices, and the controller's last message */
            cv_begin(240, 48, C_BLACK);
            cv_text(6, 2, &FONT_XS, ud_text(u), C_GREEN);
            if (hm.addr)
                cv_text(6, 20, &FONT_XS, hm_text(u), C_HI);
            cv_blit(0, 166);
        }
#endif
        footer("SEL: SORT   GLO: MUSIC FROM", 0);
        return;
    }
    top = lib.pick > VIS / 2 ? (uint32_t)lib.pick - VIS / 2 : 0;
    if (n > VIS && top + VIS > n)
        top = n - VIS;
    if (lib.vis[0].i != top) {           /* scrolled: the rows already read move with it (nothing read again) */
        __typeof__(lib.vis[0]) old[VIS];
        uint8_t ok[VIS];
        int j;
        memcpy(old, lib.vis, sizeof old);
        memcpy(ok, lib.vis_ok, sizeof ok);
        for (r = 0; r < VIS; r++) {
            lib.vis_ok[r] = 0;
            lib.vis[r].i = top + (uint32_t)r;
            for (j = 0; j < VIS; j++)
                if (ok[j] && old[j].i == top + (uint32_t)r) {
                    lib.vis[r] = old[j];
                    lib.vis_ok[r] = 1;
                }
        }
    }
    lib_pending = 0;
    for (r = 0; r < VIS; r++) {
        uint32_t i = top + (uint32_t)r;
        int lit = (int32_t)i == lib.pick;
        cv_begin(240, 20, lit ? C_LINE : C_BLACK);
        if (i < n) {
            if ((!lib.vis_ok[r] || lib.vis[r].i != i) && !read && (au_slack() || lit)) {
                lib_row(r, i);           /* (one row a frame, while the sound has bytes enough ahead: playback first) */
                read = 1;
            }
            if (lib.vis_ok[r] && lib.vis[r].i == i) {
                cv_text(6, 2, &FONT_XS, lib.vis[r].title, lit ? C_WHITE : C_AMB);
                put_fix(t, (int32_t)(lib.vis[r].bpm100 / 10u), 1);
                cv_rect(186, 0, 54, 20, lit ? C_LINE : C_BLACK);
                cv_text(234 - text_w(&FONT_XS, t), 2, &FONT_XS, t, C_GRAY);
            } else {
                cv_text(6, 2, &FONT_XS, "...", C_DIM);
                lib_pending = 1;         /* (a next frame reads it) */
            }
        } else
            lib.vis_ok[r] = 0;
        cv_blit(0, (uint32_t)(46 + 19 * r));
    }
    footer("SAVE LOADS  SEL: SORT  OCT-/+: DECK 1/2", 0);
}

static void draw_net(void)
{
    char t[48], *q, ssid[33];
    int i;
    if (ui.typing) {
        cv_begin(240, 48, C_BLACK);
        cv_text(6, 2, &FONT_XS, "PASSWORD FOR", C_GRAY);
        cv_text(6, 20, &FONT_B, ui.ssid, C_WHITE);
        cv_blit(0, 24);
        cv_begin(240, 48, C_BLACK);
        q = sput(t, ui.pass_n > 24 ? ui.pass + ui.pass_n - 24 : ui.pass);
        *q++ = (char)ui.ch, *q = 0;
        cv_text(6, 10, &FONT_B, t, C_HI);
        cv_rect(6 + text_w(&FONT_B, t) - text_w(&FONT_B, "W"), 30, text_w(&FONT_B, "W"), 2, C_WHITE);
        cv_blit(0, 72);
        cv_begin(240, 48, C_BLACK);
        cv_text(6, 2, &FONT_XS, "SELECT: LETTER   OCT+: NEXT", C_GRAY);
        cv_text(6, 18, &FONT_XS, "OCT-: BACK   SAVE: JOIN   HOME: LEAVE", C_GRAY);
        cv_blit(0, 120);
        cv_begin(240, 48, C_BLACK);
        cv_blit(0, 168);
        footer("", 0);
        return;
    }
    for (i = 0; i < SET_ROWS; i += 2) {  /* the rows, two to a strip: the name, its value on the right */
        int r;
        cv_begin(240, 36, C_BLACK);      /* (18 rows: the seven fit above the status) */
        for (r = i; r < i + 2 && r < SET_ROWS; r++) {
            static const char *const NAME[SET_ROWS] = {"PLAYERS", "FIRST PLAYER", "METRONOME CLICK", "BEAT JUMP",
                                                       "FX MIX", "OUTPUT", "WIFI NETWORK", "MUSIC FROM"};
            int32_t y = (r - i) * 18, lit = r == ui.set_row;
            uint16_t col = lit ? C_WHITE : C_GRAY;
            if (lit)
                cv_rect(0, y, 240, 18, C_LINE);
            cv_text(10, y + 2, &FONT_XS, NAME[r], col);
            q = t;
            switch (r) {
            case SR_PLAYERS:
                put_int(t, set.ndecks);
                break;
            case SR_FIRST:
                q = put_int(t, set.first);
                if (set.ndecks > 1)
                    put_int(sput(q, " - "), set.first + set.ndecks - 1);
                break;
            case SR_CLICK:
                sput(t, set.click ? "ON" : "OFF");
                break;
            case SR_JUMP:
                sput(put_int(t, JUMPS[set.jump]), JUMPS[set.jump] == 1 ? " BEAT" : " BEATS");
                break;
            case SR_FXMIX:
                sput(put_int(t, set.fxwet), "%");
                break;
            case SR_SPLIT:
                sput(t, set.split == 1 ? "L CUE / R MASTER" : set.split == 2 ? "L MASTER / R CUE" : "STEREO");
                break;
            case SR_SOURCE:
                if (src_pick >= 0)
                    sput(t, src_pick ? "USB: SAVE" : "COMPUTER: SAVE");
                else
                    sput(t, set.drives ? "USB DRIVE" : "COMPUTER");
                break;
            case SR_WIFI: {
                int rssi = 0, sec = 0;
                if (plat_wifi_found(ui.net_pick, ssid, &rssi, &sec)) {
                    ssid[16] = 0;
                    sput(sput(t, ssid), sec ? (plat_wifi_kept(ssid) ? " KEPT" : " LOCK") : " OPEN");
                } else
                    sput(t, "SEL: LOOK");
                break;
            }
            }
            cv_text(230 - text_w(&FONT_XS, t), y + 2, &FONT_XS, t, lit ? C_HI : C_AMB);
        }
        cv_blit(0, (uint32_t)(24 + 18 * i));
    }
    cv_begin(240, 48, C_BLACK);          /* the network: joined, the packets, who else is on it */
    q = sput(t, plat_wifi_ssid()[0] ? plat_wifi_ssid() : "NO NETWORK");
    cv_text(10, 2, &FONT_XS, t, plat_wifi_ip() ? C_HI : C_GRAY);
    q = sput(put_int(t, (int32_t)lk_view.sent), " OUT  ");
    sput(put_int(q, (int32_t)lk_view.heard), " IN");
    cv_text(230 - text_w(&FONT_XS, t), 2, &FONT_XS, t, C_DIM);
    {
        int32_t x = 10, shown = 0;
        for (i = 0; i < LK_PEERS; i++) {
            volatile lk_peer_t *p = &lk_view.peer[i];
            if (!p->number)
                continue;
            q = put_int(t, p->number);
            *q++ = ' ';
            ascii(q, 12, (const char *)p->name);
            if (p->master)
                sput(q + strlen(q), " M");
            if (x + text_w(&FONT_XS, t) > 234)
                break;
            x = cv_text(x, 20, &FONT_XS, t, p->conflict ? C_RED : p->master ? C_ORANGE : C_AMB) + 10;
            shown++;
        }
        if (!shown)
            cv_text(10, 20, &FONT_XS, "NO OTHER PLAYERS HEARD", C_DIM);
    }
    cv_blit(0, 168);                     /* (under the rows' four strips) */
    footer("NOT AFFILIATED WITH ALPHATHETA/PIONEER DJ", 0);
}

/* the heap's largest free block (a few mallocs, each given back): what a buffer more could take */
static uint32_t heap_largest(void)
{
    uint32_t lo = 0, hi = 262144u;
    while (hi - lo > 1024u) {
        uint32_t mid = (lo + hi) / 2u;
        void *p = malloc(mid);
        if (p)
            free(p), lo = mid;
        else
            hi = mid;
    }
    return lo;
}

/* the diagnostics: what makes the sound skip (the drive's reads, the decks' buffers, the loop, the heap, USB) */
#define DG_LINES 12
static char dg_txt[DG_LINES][64];
static uint16_t dg_col[DG_LINES];
static void draw_diag(void)
{
    char *q;
    uint32_t secs = (plat_ms() - dg.since) / 1000u, cap, k;
    int n = 0, i;
    q = sput(put_int(dg_txt[n], (int32_t)secs), " S SINCE SEL   ");
    sput(put_int(q, (int32_t)(secs ? dg.frames / secs : 0)), " LOOPS/S");
    dg_col[n++] = C_GRAY;
    for (k = 0; k < 2; k++) {            /* each deck: the skips, its least decoded ahead, its window */
        uint32_t ahead = au_dg_window((int)k, &cap);
        int32_t least = au_dg.least[k];
        q = sput(put_int(sput(dg_txt[n], "DECK "), (int32_t)k + 1), "  SKIPS ");
        q = put_int(q, (int32_t)au_dg.skips[k]);
        q = sput(q, "  LEAST ");
        q = put_int(q, least >= (int32_t)AU_RING ? -1 : least * 1000 / 44100);
        q = sput(q, "MS  ");
        q = put_int(q, (int32_t)(ahead / 1024u));
        q = sput(q, "/");
        sput(put_int(q, (int32_t)(cap / 1024u)), "K");
        dg_col[n++] = au_dg.skips[k] ? C_RED : k ? C_D2 : C_D1;
    }
    q = sput(put_int(sput(dg_txt[n], "READS "), (int32_t)dg.reads), "  AVG ");
    q = put_int(q, (int32_t)(dg.reads ? dg.read_ms * 10u / dg.reads : 0));   /* (tenths of a ms) */
    q = sput(q, "/10 MS  MAX ");
    sput(put_int(q, (int32_t)dg.read_max), " MS");
    dg_col[n++] = dg.read_max >= 100u ? C_ORANGE : C_HI;
    q = sput(put_int(sput(dg_txt[n], "READ FAILS "), (int32_t)dg.fails), "  SECTORS ");
    put_int(q, (int32_t)dg.sectors);
    dg_col[n++] = dg.fails ? C_RED : C_HI;
    q = sput(put_int(sput(dg_txt[n], "SLOW READS 50MS "), (int32_t)dg.slow[0]), "  200 ");
    q = sput(put_int(q, (int32_t)dg.slow[1]), "  500 ");
    put_int(q, (int32_t)dg.slow[2]);
    dg_col[n++] = dg.slow[1] || dg.slow[2] ? C_ORANGE : C_HI;
    q = sput(put_int(sput(dg_txt[n], "DROPS "), (int32_t)au_dg.drops), " RD ");   /* the skips, by what the loop was at */
    q = sput(put_int(q, (int32_t)au_dg.why[WH_SOUND_RD]), " LD ");
    q = sput(put_int(q, (int32_t)au_dg.why[WH_OTHER_RD]), " DE ");
    q = sput(put_int(q, (int32_t)au_dg.why[WH_DECODE]), " DR ");
    q = sput(put_int(q, (int32_t)au_dg.why[WH_DRAW]), " NT ");
    q = sput(put_int(q, (int32_t)au_dg.why[WH_NET]), " EL ");
    put_int(q, (int32_t)au_dg.why[WH_ELSE]);
    dg_col[n++] = au_dg.drops ? C_RED : C_HI;
    q = sput(put_int(sput(dg_txt[n], "LOOP MAX "), (int32_t)dg.loop_max), " MS   HEAP FREE ");
    sput(put_int(q, (int32_t)(heap_largest() / 1024u)), "K");
    dg_col[n++] = dg.loop_max >= 150u ? C_ORANGE : C_HI;
#ifndef PLAT_HOST
    {
        char u[64];
        sput(dg_txt[n], ud.n ? ud_text(u) : "USB: NO DEVICES TAKEN");
        dg_col[n++] = C_GREEN;
        if (hm.addr) {
            sput(dg_txt[n], hm_text(u));
            dg_col[n++] = C_HI;
        }
        if (msc.dev) {
            sput(sput(dg_txt[n], "DRIVE: "), msc_diag_text());
            dg_col[n++] = C_GRAY;
        }
    }
#endif
    q = sput(put_int(sput(dg_txt[n], "LINK OUT "), (int32_t)lk_view.sent), "  IN ");
    sput(put_int(q, (int32_t)lk_view.heard), plat_wifi_ip() ? "" : "  (NO WIFI)");
    dg_col[n++] = C_DIM;
    for (i = 0; i < DG_LINES; i += 3) {  /* three lines a strip (the canvas: 48 rows) */
        int j;
        cv_begin(240, 48, C_BLACK);
        for (j = i; j < i + 3 && j < n; j++)
            cv_text(6, 1 + 16 * (j - i), &FONT_XS, dg_txt[j], dg_col[j]);
        cv_blit(0, (uint32_t)(24 + 16 * i));
    }
    footer("SEL: COUNT FROM NOW   GLO: BACK", 0);
}

static void lights(void)
{
    const deck_t *d = focus();
    uint32_t b = 0, k = 0, dimk = 0, h;
    int i;
    if (ui.hot)                          /* (every button lit dim; bright: its function on) */
        b |= 1u << B_ARP;
    if (lk_view.local_master == d->number)
        b |= 1u << B_LFO;
    if (ui.fx)
        b |= 1u << B_FX;
    if (d->synced && ui.page == PG_DECKS)
        b |= 1u << B_SEL;
    if (d->master_tempo && ui.page == PG_DECKS)
        b |= 1u << B_ENV;
    if (set.split && ui.page == PG_DECKS && mxc[clamp(dk.focus - set.first, 0, AU_VOICES - 1)].cue)
        b |= 1u << B_EDIT;
    b |= 1u << (ui.page == PG_DECKS || ui.page == PG_BROWSE ? B_HOME : B_GLO);   /* (DIAG: GLO too) */
    for (i = 0; i < dk.ndecks && i < 2; i++) {   /* each deck's octave */
        const deck_t *x = &dk.deck[i];
        uint32_t on = 0, dim = 0;
        double c = x->cue_point_ms - deck_position(x, now_s());   /* (at the cue point: within 30 ms) */
        if (!x->rekordbox_id)
            continue;
        if (ui.fx) {                     /* FX mode: every pad dim, the ones held lit */
            dimk |= (0xFFFu & ~(ui.keys >> (12 * i))) << (12 * i);
            k |= (ui.keys >> (12 * i) & 0xFFFu) << (12 * i);
            continue;
        }
        dim |= 1u << K_CUE | 1u << K_PLAY | 1u << K_NUDGE_DN | 1u << K_NUDGE_UP | 1u << K_BEAT_LOOP |
               1u << K_JUMP_BACK | 1u << K_JUMP_FWD | 1u << K_LOOP_IN;
        if (x->playing) {                /* PLAY with the beat: lit on it, dim between (the bar's first: C too) */
            double fr;
            int bb = bar_beat(x, deck_position(x, now_s()), &fr);
            if (!bb || fr < 0.3) {
                on |= 1u << K_PLAY;
                if (bb == 1)
                    on |= 1u << K_BEAT_LOOP;
            } else
                dim |= 1u << K_PLAY;
        }
        if (x->cue_playing || (!x->playing && x->has_cue_point && c > -30 && c < 30))
            on |= 1u << K_CUE;
        if (ui.nudge[i])
            on |= 1u << (ui.nudge[i] > 0 ? K_NUDGE_UP : K_NUDGE_DN);
        if (x->loop_in || x->looping)    /* the loop keys: lit in a loop, the reloop key dim with a loop to go back to */
            on |= 1u << K_LOOP_IN;
        if (x->looping)
            on |= 1u << K_LOOP_OUT | 1u << K_RELOOP;
        else if (x->has_loop)
            dim |= 1u << K_RELOOP;
        dim |= 1u << K_LOOP_HALF | 1u << K_LOOP_DOUBLE;   /* (a loop's size, or the beat jump's) */
        if (x->looping && loop_x8(x) == 32)
            on |= 1u << K_BEAT_LOOP;
        if (ui.hot) {                    /* HOT CUE mode: A .. E lit with a hot cue, dim without */
            int n;
            on &= HOT_KEEP, dim &= HOT_KEEP;
            for (n = 0; n < 8; n++)
                *(x->track.hot_set >> n & 1u ? &on : &dim) |= 1u << HOTKEY[n];
        }
        k |= on << (12 * i);
        dimk |= (dim & ~on) << (12 * i);
    }
    if (d->rekordbox_id)                 /* the memory point keys (the deck in focus): dim, the two to go lit with any */
        dimk |= (d->track.ncues ? 1u << K_MEM_PREV | 1u << K_MEM_NEXT : 0u) | 1u << K_MEM_SET;
    h = b * 31u ^ k * 131u ^ dimk;
    if (h != ui.light_h) {
        ui.light_h = h;
        plat_lights(b, k, ((1u << NB) - 1u) & ~b, dimk, 1);
    }
}

/* ------------------------------------------------------------------ the loop --- */
void app_init(void) {}

void app_ui_init(void)
{
    pal[0] = RGB(38, 30, 62);            /* the DJ theme: violet greys, purple, cyan (gfx.c's steps) */
    pal[1] = RGB(90, 78, 128);
    pal[2] = RGB(170, 160, 206);
    pal[3] = RGB(176, 120, 255);
    pal[4] = RGB(90, 210, 255);
    lcd_fill(0, 0, 240, 240, C_BLACK);
    set_load();
    cr_init();
    fx_mem = (uint8_t *)keep(FX_BUF);   /* (first in the cache RAM; else the heap's, if it has room; else none) */
    fx_wet = set.fxwet * 4096 / 100;
    mx_split = set.split;
    decks_setup();
    {
        int k;                           /* the decks' sound first, whole, before WiFi and the library cut the heap up */
        for (k = 0; k < AU_VOICES; k++)
            au_reserve(k, 0);
    }
    plat_wifi_on(1);                     /* it joins the networks kept */
    if (set.drives)
        usb_drives(1);
    page(PG_DECKS);
    app_say("DJ-FM 1500", "PRO DJ LINK COMPATIBLE");
}

static void net_frame(void)
{
    uint32_t ip = plat_wifi_ip();
    static uint32_t last_ip;
    {   /* the radio with no network joined looks for its networks over and over, and each look takes the processor
         * from the decks for up to 2 s (DIAG: LOOP MAX 1898 MS, the reads all under 14 ms): once a deck plays with no
         * network it is turned off, and stays off until the next start. It is not turned on again here: that was
         * tried (on 3 s after the decks stopped) and the FM-1 restarted twice in a minute, the heap by then cut up
         * by the library and the decks. Not on the SETTINGS page: a network is being picked */
        int k, playing = 0;
        for (k = 0; k < dk.ndecks; k++)
            playing |= dk.deck[k].playing;
        if (!wifi_parked && playing && !ip && ui.page != PG_NET && plat_wifi_state() != WIFI_OFF &&
            plat_wifi_state() != WIFI_ADDRESS) {
            plat_wifi_on(0);
            wifi_parked = 1;
            app_say("WIFI OFF", "NO NETWORK: ON AGAIN AT THE NEXT START");
        }
    }
    if (ip != last_ip) {
        uint8_t mac[6] = {0x02, 0x46, 0x54, 0x4E, 0, 0};   /* locally administered, from the chip's id */
        const uint8_t *uid = plat_chip_uid();
        if (uid)
            mac[4] = (uint8_t)(uid[0] ^ uid[2] ^ uid[4]), mac[5] = (uint8_t)((uid[1] ^ uid[3] ^ uid[5]) & 0xF0u);
        lk_set_address(ip, mac);
        last_ip = ip;
        ui.redraw = 1;
    }
#ifndef PLAT_HOST
    if (ip)
        net_start();
#endif
}

#ifndef PLAT_HOST
/* where felucca-bsp's last probe stopped (patches/0001: uh.why): the hub, its port and that port's status, the probes */
static const char *usbh_why(char *t)
{
    static const char *const W[] = {"", "NO DESCRIPTOR", "NO ADDRESS", "NO CONFIGURATION", "HUB: NO CONFIGURATION",
                                    "HUB: NO DESCRIPTOR", "HUB PORTS EMPTY", "LOW SPEED DEVICE", "PORT RESET FAILED",
                                    "PORT NOT ENABLED", "NOT TAKEN", "HUB: NO STATUS", "HUB BEHIND A HUB", "TAKEN"};
    static const char HX[] = "0123456789ABCDEF";
    char *q;
    int k;
    if (!uh.probes || !set.drives)
        return "";
    q = sput(t, uh.why < sizeof W / sizeof W[0] ? W[uh.why] : "?");
    if (uh.why == 1u && !uh.why_depth) {   /* the drive straight on the cable: why it did not answer, the tries */
        q = sput(q, uh.why_err == -1 ? " NO ANSWER" : uh.why_err == -2 ? " STALL" : uh.why_err == -3 ? " TIMEOUT" : " SHORT");
        q = put_int(sput(q, " X"), uh.why_try);
    }
    if (uh.why_port) {
        q = put_int(sput(q, " P"), uh.why_port);
        q = sput(q, " S");
        for (k = 12; k >= 0; k -= 4)
            *q++ = HX[(uh.why_st >> k) & 15u];
        *q = 0;
    }
    put_int(sput(q, " #"), uh.probes);
    return t;
}
#else
static const char *usbh_why(char *t) { (void)t; return ""; }
#endif

static int usbh_last = -1;             /* the USB host's last change (plat_usb_host_msg), for the screen */
static const char *usbh_text(void)
{
    static const char *const M[] = {"", "HOST ON", "HOST OFF", "DEVICE TAKEN", "NOTHING USABLE", "LOW SPEED: NO",
                                    "DEVICE LOST"};
    int st = plat_usb_host_state();
    if (usbh_last > 0 && usbh_last < 7)
        return M[usbh_last];
    return st == USBH_OFF ? "PORT: COMPUTER" : st == USBH_LOOKING ? "LOOKING" : "CONNECTED";
}

static void drive_frame(void)
{
    {
        int m = plat_usb_host_msg();
        if (m != USBH_MSG_NONE) {
            usbh_last = m;
            ui.redraw = 1;
        }
    }
    int st = drive_poll();
    if (st == 2 && lib.state == LIB_NONE) {
        lib.state = LIB_STARTING;
        ui.redraw = ui.full = 1;
        lib_open();
        ui.full = 1;
    } else if (st != 2 && (lib.state == LIB_READY || lib.state == LIB_STARTING)) {
        lib_close();
        app_say("USB", "DRIVE GONE");
        ui.full = 1;
    } else if (st != 2 && lib.state == LIB_FAILED && !st)
        lib.state = LIB_NONE;
#ifndef PLAT_HOST
    else if (st == 2 && lib.state == LIB_FAILED && set.drives && strcmp(lib.why, "NO MEMORY") && msc_try_other()) {
        lib.state = LIB_NONE;            /* (another of the hub's drives: its library looked for; lib_fail closed) */
        ui.full = 1;
    }
#endif
}

/* MIDI that comes in (a computer's clock, a lighting program's LED feedback): not used, let go. Left in the ring, a
 * full ring holds the USB back (felucca-bsp's ep1_take NAKs), and with it the SysEx: the drive, the updates */
static void midi_drop(void)
{
    uint32_t pk;
    int port, n = 0;
    while (n++ < 256 && plat_midi_in(&pk, &port))
        ;
}

void app_frame(void)
{
    static uint32_t last_draw, last_peers, last_frame;
    uint32_t now = plat_ms();
    if (last_frame && now - last_frame > dg.loop_max)   /* (the diagnostics: the main loop's longest gap) */
        dg.loop_max = now - last_frame;
    last_frame = now;
    dg.frames++;
    if (!dg.since)
        dg.since = now;
    midi_drop();
    input();
    dg_where = WH_NET;
    net_frame();
    dg_where = WH_ELSE;
#ifndef PLAT_HOST
    usbdev_frame();                      /* the hub's other devices: a MIDI controller's packets, ports plugged */
    if (ud.news) {                       /* what is on the hub now, said */
        char t[64];
        ud.news = 0;
        if (ud.n)
            app_say("USB", ud_text(t));
    }
#endif
    drive_frame();
    sync_step();
    end_step();
    dg_where = WH_DECODE;
    au_step();
    dg_where = WH_ELSE;
    ext_serve();
    sc_serve();
    mx_frame();
    fx_tick();
    click_plan();
    reap();
    lights();
    if (ui.msg_until && now >= ui.msg_until) {
        ui.msg_until = 0;
        ui.redraw = 1;
    }
    if (ui.page == PG_DIAG && now - last_draw >= 500u)   /* the diagnostics: twice a second */
        ui.redraw = 1;
    if (lk_view.heard / 50u != last_peers && ui.page == PG_NET)
        last_peers = lk_view.heard / 50u, ui.redraw = 1;
    if ((ui.page == PG_DECKS || (ui.page == PG_BROWSE && lib_pending)) && now - last_draw >= 40u)
        ui.redraw = 1;                   /* (the rows themselves draw only when they change) */
    if (now - last_draw >= 1000u)
        ui.redraw = 1;
    if (ui.redraw && !ui.full && ui.page == PG_DECKS &&
        (now - last_draw < 40u || (au_low() && now - last_draw < 200u)))
        return;                          /* (knobs turned: at most one picture every 40 ms; the sound short: later) */
    if (ui.redraw) {
        ui.redraw = 0;
        last_draw = now;
        dg_where = WH_DRAW;
        if (ui.full)
            lcd_fill(0, 22, 240, 218, C_BLACK);
        draw_header();
        if (ui.page == PG_DECKS)
            draw_decks();
        else if (ui.page == PG_BROWSE)
            draw_browse();
        else if (ui.page == PG_DIAG)
            draw_diag();
        else
            draw_net();
        ui.full = 0;
        dg_where = WH_ELSE;
    }
}

/* ----------------------------------------------------------- the host simulator --- */
#ifdef PLAT_HOST
/* the network in a script: lk_step every simulated millisecond, what it sends counted (and kept in a log, "netlog
 * FILE"), datagrams from others put in ("netin PORT A.B.C.D HEX"). FM1D_LIVE=1 in the environment: real UDP on this
 * computer's network instead, the script's waits in real time (Foton's DJ Link panel on the same network sees the
 * players). A drive: "usbdisk FILE" (an image: FAT16, FAT32 or exFAT, with an MBR, a GPT or none), "usbdisk out". */
#include <stdlib.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>

static FILE *netlog;
static uint32_t n_ka, n_status, n_pos, n_beat, n_ctl;
static int live = -1, lsock[3] = {-1, -1, -1};
static uint32_t live_bcast, live_ip;
static struct timespec live_t0;

static djl_status_t sent_st[8];          /* each of our players' last status and position, as sent (parsed back) */
static djl_position_t sent_pos[8];

static void host_send(uint32_t port, const uint8_t *b, uint32_t n, uint32_t ip)
{
    uint32_t i;
    djl_packet_t pk;
    int kind = djl_parse(b, n, &pk);
    if (kind == DJL_STATUS && pk.u.st.device > 0 && pk.u.st.device < 8)
        sent_st[pk.u.st.device] = pk.u.st;
    if (kind == DJL_POSITION && pk.u.pos.device > 0 && pk.u.pos.device < 8)
        sent_pos[pk.u.pos.device] = pk.u.pos;
    if (port == 50000u)
        n_ka++;
    else if (port == 50002u)
        n_status++;
    else if (n > 10 && b[10] == 0x0Bu)
        n_pos++;
    else if (n > 10 && b[10] == 0x28u)
        n_beat++;
    else
        n_ctl++;
    if (netlog) {
        fprintf(netlog, "%u %u ", (unsigned)plat_ms(), (unsigned)port);
        for (i = 0; i < n; i++)
            fprintf(netlog, "%02x", b[i]);
        fputc('\n', netlog);
    }
    if (live > 0 && lsock[port - 50000u] >= 0) {
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = ip ? ip : live_bcast;
        sendto(lsock[port - 50000u], b, n, 0, (struct sockaddr *)&a, sizeof a);
    }
}

static void live_start(void)
{
    struct ifaddrs *ifs, *f;
    int i;
    live = getenv("FM1D_LIVE") && getenv("FM1D_LIVE")[0] == '1';
    if (!live)
        return;
    if (getifaddrs(&ifs) == 0) {
        for (f = ifs; f; f = f->ifa_next)
            if (f->ifa_addr && f->ifa_addr->sa_family == AF_INET && f->ifa_netmask && !(f->ifa_flags & IFF_LOOPBACK) &&
                (f->ifa_flags & IFF_BROADCAST) && (f->ifa_flags & IFF_UP)) {
                live_ip = ((struct sockaddr_in *)f->ifa_addr)->sin_addr.s_addr;
                live_bcast = live_ip | ~((struct sockaddr_in *)f->ifa_netmask)->sin_addr.s_addr;
                break;
            }
        freeifaddrs(ifs);
    }
    for (i = 0; i < 3; i++) {
        struct sockaddr_in a;
        int on = 1, s = socket(AF_INET, SOCK_DGRAM, 0);
        setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#ifdef SO_REUSEPORT
        setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on);
#endif
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)(50000 + i));
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) {
            close(s);
            s = -1;
        } else
            fcntl(s, F_SETFL, O_NONBLOCK);
        lsock[i] = s;
    }
    clock_gettime(CLOCK_MONOTONIC, &live_t0);
    printf("  live: UDP on %s", inet_ntoa((struct in_addr){live_ip}));   /* (inet_ntoa's one buffer: two calls) */
    printf(" (broadcast %s)\n", inet_ntoa((struct in_addr){live_bcast}));
}

void app_host_ms(void)
{
    uint32_t now = plat_ms(), ip;
    if (live < 0)
        live_start();
    ip = live > 0 ? live_ip : plat_wifi_ip();
    if (live > 0) {                      /* real time: the simulated millisecond waits for the real one */
        struct timespec t;
        int i;
        clock_gettime(CLOCK_MONOTONIC, &t);
        while ((double)(t.tv_sec - live_t0.tv_sec) * 1000 + (t.tv_nsec - live_t0.tv_nsec) / 1e6 < now) {
            usleep(200);
            clock_gettime(CLOCK_MONOTONIC, &t);
        }
        for (i = 0; i < 3; i++) {
            uint8_t b[0x220];
            struct sockaddr_in from;
            socklen_t fl = sizeof from;
            ssize_t n;
            while (lsock[i] >= 0 &&
                   (n = recvfrom(lsock[i], b, sizeof b, 0, (struct sockaddr *)&from, &fl)) > 0)
                lk_recv((uint32_t)(50000 + i), b, (uint32_t)n, from.sin_addr.s_addr, now, host_send);
        }
    }
    {
        static uint32_t seen_ip;
        if (ip != seen_ip) {
            uint8_t mac[6] = {0x02, 0x46, 0x54, 0x4E, 0x00, 0x10};
            lk_set_address(ip, mac);
            seen_ip = ip;
        }
    }
    lk_running(1);
    lk_step(now, host_send);
}

int app_host_cmd(const char *cmd, const char *a, const char *b, const char *c, const char *d)
{
    (void)d;
    if (!strcmp(cmd, "usbdisk")) {       /* usbdisk FILE | usbdisk out */
        if (disk)
            fclose(disk), disk = 0;
        disk_on = 0;
        if (strcmp(a, "out")) {
            disk = fopen(a, "rb");
            if (!disk) {
                printf("usbdisk: no file %s\n", a);
                return 1;
            }
            disk_on = 1;
        }
        return 1;
    }
    if (!strcmp(cmd, "netlog")) {        /* netlog FILE | netlog off */
        if (netlog)
            fclose(netlog), netlog = 0;
        if (strcmp(a, "off"))
            netlog = fopen(a, "w");
        return 1;
    }
    if (!strcmp(cmd, "netin")) {         /* netin PORT A.B.C.D HEX: a datagram from another device */
        uint8_t buf[0x220];
        uint32_t n = 0;
        const char *h = c;
        struct in_addr ia;
        while (h[0] && h[1] && n < sizeof buf) {
            unsigned v;
            sscanf(h, "%2x", &v);
            buf[n++] = (uint8_t)v;
            h += 2;
        }
        inet_aton(b, &ia);
        lk_recv((uint32_t)atoi(a), buf, n, ia.s_addr, plat_ms(), host_send);
        return 1;
    }
    if (!strcmp(cmd, "peer")) {          /* peer N master|plain BPM: another player's status (a player, Foton) */
        djl_status_t s;
        uint8_t buf[DJL_MAX_LEN];
        uint32_t n;
        djl_status_init(&s);
        s.device = atoi(a);
        strcpy(s.name, "Peer");
        s.master = !strcmp(b, "master");
        s.playing = 1;
        s.has_bpm = 1;
        s.bpm = c[0] ? atof(c) : 120;
        s.sync_number = 1;
        s.handoff_to = -1;
        n = djl_enc_status(buf, &s, "Peer");
        lk_recv(50002, buf, n, htonl(0xC0A80100u | (uint32_t)s.device), plat_ms(), host_send);
        n = djl_keepalive(buf, "Peer", s.device, (const uint8_t[6]){2, 0, 0, 0, 0, (uint8_t)s.device},
                          (const uint8_t[4]){192, 168, 1, (uint8_t)s.device}, 1);
        lk_recv(50000, buf, n, htonl(0xC0A80100u | (uint32_t)s.device), plat_ms(), host_send);
        return 1;
    }
    if (!strcmp(cmd, "control")) {       /* control KIND FROM: a command from another device (sync_on, master, ...) */
        uint8_t buf[DJL_MAX_LEN];
        int k = !strcmp(a, "sync_on") ? DJL_SYNC_ON : !strcmp(a, "sync_off") ? DJL_SYNC_OFF
              : !strcmp(a, "master") ? DJL_BECOME_MASTER : !strcmp(a, "request") ? DJL_HANDOFF_REQUEST
                                                                                    : DJL_HANDOFF_RESPONSE;
        uint32_t n = djl_enc_control(buf, k, atoi(b), 1, "Peer");
        lk_recv(50001, buf, n, htonl(0xC0A80100u | (uint32_t)atoi(b)), plat_ms(), host_send);
        return 1;
    }
    (void)c;
    return 0;
}

int app_expect(const char *what, int *got)
{
    const deck_t *d = focus();
    if (!strcmp(what, "pitch100_1") || !strcmp(what, "pitch100_2")) {   /* (a deck's pitch, in focus or not) */
        *got = (int)djl_round(dk.deck[what[9] - '1'].pitch * 100);
        return 1;
    }
    if (!strcmp(what, "hotmode")) { *got = ui.hot; return 1; }
    if (!strcmp(what, "split")) { *got = set.split; return 1; }
    if (!strcmp(what, "cue1") || !strcmp(what, "cue2")) { *got = mxc[what[3] - '1'].cue; return 1; }
    if (!strcmp(what, "hot_set")) { *got = d->track.hot_set; return 1; }
    if (!strcmp(what, "keepalives")) *got = (int)n_ka;
    else if (!strcmp(what, "statuses")) *got = (int)n_status;
    else if (!strcmp(what, "positions")) *got = (int)n_pos;
    else if (!strcmp(what, "beats")) *got = (int)n_beat;
    else if (!strcmp(what, "controls")) *got = (int)n_ctl;
    else if (!strcmp(what, "tracks")) *got = (int)lib_count();
    else if (!strcmp(what, "lib")) *got = lib.state;
    else if (!strcmp(what, "focus")) *got = dk.focus;
    else if (!strcmp(what, "loaded")) *got = (int)d->rekordbox_id;
    else if (!strcmp(what, "playing")) *got = d->playing;
    else if (!strcmp(what, "grid")) *got = (int)d->track.grid.n;
    else if (!strcmp(what, "pitch100")) *got = (int)djl_round(d->pitch * 100);
    else if (!strcmp(what, "position")) *got = (int)deck_position(d, now_s());
    else if (!strcmp(what, "cue")) *got = d->has_cue_point ? (int)d->cue_point_ms : -1;
    else if (!strcmp(what, "master")) *got = lk_view.local_master;
    else if (!strcmp(what, "remote_master")) *got = lk_view.remote_master;
    else if (!strcmp(what, "synced")) *got = d->synced;
    else if (!strcmp(what, "ndecks")) *got = dk.ndecks;
    else if (!strcmp(what, "page")) *got = ui.page;
    else if (!strcmp(what, "wave")) *got = wave_n[d - dk.deck];
    else if (!strcmp(what, "looping")) *got = d->looping;
    else if (!strcmp(what, "has_loop")) *got = d->has_loop;
    else if (!strcmp(what, "loop_in")) *got = d->loop_in;
    else if (!strcmp(what, "loop_start")) *got = (int)d->loop_start_ms;
    else if (!strcmp(what, "loop_len")) *got = (int)(d->loop_end_ms - d->loop_start_ms);
    else if (!strcmp(what, "loop_x8")) *got = loop_x8(d);
    else if (!strcmp(what, "range")) *got = RANGE[d->pitch_range & 3u];
    else if (!strcmp(what, "mt")) *got = d->master_tempo;
    else if (!strcmp(what, "cues")) *got = (int)d->track.ncues;
    else if (!strcmp(what, "jump")) *got = JUMPS[set.jump];
    else if (!strcmp(what, "mid")) *got = mx.eq[(d - dk.deck) & 1][MX_MID];   /* (the deck in focus's channel) */
    else if (!strcmp(what, "filter")) *got = mx.filt[(d - dk.deck) & 1];
    else if (!strcmp(what, "fader")) *got = mx.fader[(d - dk.deck) & 1];
    else if (!strcmp(what, "fx")) *got = ui.fx;
    else if (!strcmp(what, "roll")) *got = rl[(d - dk.deck) & 1].div;
    else if (!strcmp(what, "fxkind")) *got = fxc[(d - dk.deck) & 1].kind;
    else if (!strcmp(what, "fxon")) *got = fxc[(d - dk.deck) & 1].on;
    else if (!strcmp(what, "fxwet")) *got = set.fxwet;
    else if (!strcmp(what, "fxmem")) *got = fx_mem != 0;
    else if (!strcmp(what, "click")) *got = set.click;
    else if (!strcmp(what, "in_loop"))   /* the playhead inside the loop (1) */
        *got = deck_position(d, now_s()) >= d->loop_start_ms && deck_position(d, now_s()) < d->loop_end_ms;
    /* what the focus deck's last status / position packet said (parsed back from the bytes sent) */
    else if (!strcmp(what, "st_loop")) *got = sent_st[d->number & 7].has_loop;
    else if (!strcmp(what, "st_loop_beats")) *got = sent_st[d->number & 7].loop_beats;
    else if (!strcmp(what, "st_loop_start")) *got = sent_st[d->number & 7].loop_start_ms;
    else if (!strcmp(what, "st_loop_end")) *got = sent_st[d->number & 7].loop_end_ms;
    else if (!strcmp(what, "st_play_state")) *got = sent_st[d->number & 7].play_state;
    else if (!strcmp(what, "st_mt")) *got = sent_st[d->number & 7].master_tempo;
    else if (!strcmp(what, "st_pitch100")) *got = (int)djl_round(sent_st[d->number & 7].pitch * 100);
    else if (!strcmp(what, "pos_ms")) *got = sent_pos[d->number & 7].position_ms;
    else if (!strcmp(what, "audio")) *got = au_state((int)(d - dk.deck));   /* 4: ready (AU_READY) */
    else if (!strcmp(what, "onair")) *got = d->on_air;
    else if (!strcmp(what, "audio_run")) *got = au && au[d - dk.deck].run;
    else if (!strcmp(what, "audio_err")) {   /* the render against the deck now, ms */
        const au_t *v = au ? &au[d - dk.deck] : 0;
        *got = !v || v->state != AU_READY ? 9999 : (int)((double)(int32_t)(au_target(v, d) - au_map(v, v->r)) * 1000.0 / v->hz);
    }
    else
        return 0;
    return 1;
}
#endif
