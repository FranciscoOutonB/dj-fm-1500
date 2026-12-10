/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* rekordbox's USB database (PIONEER/rekordbox/export.pdb, "DeviceSQL"), read a page at a time: Foton's
 * Sources/FotonCore/RekordboxPDB.swift in C. Little-endian pages; layout from Deep Symmetry's crate-digger.
 * Unencrypted by design: never the SQLCipher master.db or exportLibrary.db (LEGAL.md).
 *
 * The file stays on the USB drive: one page in RAM (4 KB), and an index of the tracks (8 bytes each: id and where its
 * row is) built when it opens, so a track by number or by id is one page read. Playlists likewise, read when asked. */
#pragma once
#include <stdint.h>

typedef int (*pdb_read_fn)(void *ctx, uint32_t off, uint8_t *buf, uint32_t n);   /* bytes read, < 0 failed */

#define PDB_TEXT 48                       /* UTF-8, cut to fit */
#define PDB_PATH 96
#define PDB_FILE 160                      /* the audio file's path: UTF-8, cut to fit */
typedef struct {
    uint32_t id;
    char title[PDB_TEXT];
    char artist[PDB_TEXT];
    char key[8];
    uint32_t bpm100;                      /* BPM x 100 */
    uint32_t dur_s;
    char anlz[PDB_PATH];                  /* "/PIONEER/USBANLZ/P016/0000A1B2/ANLZ0000.DAT" */
    char file[PDB_FILE];                  /* "/Contents/Artist/Album/Title.mp3" */
    uint32_t artist_id, key_id;
} pdb_track_t;

typedef struct {
    uint32_t id;
    uint16_t page;
    uint16_t row;                         /* the row's offset in its page */
} pdb_loc_t;

#define PDB_NPL 64                        /* playlists listed */
typedef struct {
    uint32_t id, parent, sort;
    uint8_t folder;
    char name[32];
} pdb_playlist_t;

typedef struct {
    pdb_read_fn read;
    void *ctx;
    uint32_t page_size, npages_file;
    uint32_t first[16], last[16];         /* each table's first and last page (by type, 0..15) */
    uint8_t *page;                        /* one page (malloc) */
    int32_t page_no;                      /* the page in it, -1 none */
    pdb_loc_t *loc;                       /* the tracks, in the order the database lists them (malloc) */
    uint32_t ntracks;
    pdb_playlist_t *pl;                   /* the playlists (malloc), by parent and order */
    uint32_t npl;
} pdb_t;

int pdb_open(pdb_t *db, pdb_read_fn read, void *ctx);   /* 0 = open (the tracks indexed); -1 a read failed, -2 no memory, -3 not a database (its header) */
void pdb_close(pdb_t *db);

enum { PDB_WANT_ROW = 0, PDB_WANT_ALL = 1 };          /* ALL: the artist's and key's names too (two more tables) */
int pdb_track_at(pdb_t *db, uint32_t i, pdb_track_t *t, int want);      /* the i-th track; 1 = got it */
int pdb_track_by_id(pdb_t *db, uint32_t id, pdb_track_t *t, int want);
/* each position of a list's key for sorting by it: ids the list (0: all tracks, in pdb_track_at's order), n its
 * length. ARTIST: the artist's first four letters (none: last); BPM: BPM x 100. 0 = done */
enum { PDB_BY_ARTIST = 1, PDB_BY_BPM = 2 };
int pdb_sort_keys(pdb_t *db, const uint32_t *ids, uint32_t n, int by, uint32_t *key);


/* iterating the track table directly, as it lies (what pdb_open indexes) */
typedef struct {
    uint32_t page, last, visited;
    uint32_t row, count;
    int done;
} pdb_iter_t;
void pdb_iter_begin(pdb_t *db, pdb_iter_t *it);
int pdb_iter_next(pdb_t *db, pdb_iter_t *it, pdb_track_t *t);    /* 1 a track, 0 the end, -1 a read failed */

/* playlists: pdb_open reads the tree (folders included); a playlist's tracks, in order, into ids (up to max) */
int pdb_playlist_tracks(pdb_t *db, uint32_t playlist_id, uint32_t *ids, uint32_t max);

/* a DeviceSQL string at o in b (n bytes) into UTF-8 out (size bytes): short ASCII, long ASCII, long UTF-16LE */
void pdb_string(const uint8_t *b, uint32_t n, uint32_t o, char *out, uint32_t size);
