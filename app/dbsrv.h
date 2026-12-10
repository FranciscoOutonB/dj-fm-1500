/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The players' dbserver, for what other devices ask about the tracks loaded here (Foton's DBServerHost in C,
 * Sources/FotonCore/DBServerHost.swift): the port query on TCP 12523 ("RemoteDBServer" -> the dbserver's port) and the
 * dbserver itself (DB_PORT): setup, a track's metadata menu (title, artist, album, duration, tempo, key), its beat
 * grid, its memory points (both cue lists), its waveform preview and, from the drive a piece at a time (db_ext), its
 * analysis' .EXT sections: the color waveform (PWV5), the song structure (PSSI) and the detail waveform (PWV3, only
 * when there is no color one). Artwork answers "none".
 *
 * Bytes in, bytes out, apart from how they travel (net.c on the FM-1, app/tests/dbsrv_test.c on a computer). A reply
 * is made a piece at a time (DB_CHUNK bytes at most), so a long grid never needs its whole size in memory. */
#pragma once
#include <stdint.h>
#include "deck.h"

#define DB_QUERY_PORT 12523u
#define DB_PORT 1051u                    /* (what the players use) */
#define DB_CHUNK 320u
extern uint16_t db_listen_port;          /* the port the query answers (DB_PORT; a test's own) */

enum { DB_PWV3, DB_PWV5, DB_PSSI, DB_EXT_N };   /* the .EXT's sections the dbserver gives */

/* a track, as the dbserver tells it (the app fills it: db_track) */
typedef struct {
    uint32_t id;                         /* its rekordbox id */
    uint8_t deck;                        /* the deck it is loaded in */
    const char *title, *artist;          /* UTF-8 */
    char key[8];                         /* "F#m"; "" none */
    uint32_t dur_s, bpm100;
    const grid_t *grid;
    const uint32_t *cues;                /* memory points, ms */
    uint32_t ncues;
    const uint8_t *wave;                 /* rekordbox's PWAV preview (heights and whiteness), 0: none */
    uint32_t nwave;
    uint32_t ext[DB_EXT_N];              /* the .EXT's sections' lengths, 0 none (PWV3: its entries; the others: whole) */
} db_track_t;
/* the app's: the track loaded here with this rekordbox id (1, t filled) or none (0); called from the network side */
int db_track(uint32_t id, db_track_t *t);
uint8_t db_device(void);                 /* our player number (the setup's answer) */
/* the app's: bytes off .. of t's .EXT section s, for who (a connection): how many put in dst (<= n: up to the end of
 * what is in memory), 0 not here yet (asked for: again later), -1 failed */
int db_ext(const void *who, const db_track_t *t, int s, uint32_t off, uint8_t *dst, uint32_t n);

typedef struct {
    uint8_t query;                       /* the port query's connection (12523) */
    uint8_t greeted, done;               /* the hello swapped; nothing more to say (close after the last bytes) */
    uint8_t in[256];
    uint32_t in_n;
    /* the reply being made */
    uint8_t job, part;
    uint16_t rtype;                      /* the request's type */
    uint32_t tx, id, menu_id, blen, boff, count;
} db_conn_t;

void db_open(db_conn_t *c, int query);
int db_in(db_conn_t *c, const uint8_t *b, uint32_t n);   /* bytes from the client; -1: close it */
uint32_t db_out(db_conn_t *c, uint8_t dst[DB_CHUNK]);   /* the next bytes to send; 0: nothing now */
int db_finished(const db_conn_t *c);     /* said all it will: close */
