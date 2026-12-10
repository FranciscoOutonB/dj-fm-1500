/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The players on the network, apart from how datagrams travel: what Foton Decks' DeckRig.tick does (keep-alives every
 * 1.5 s, precise position every 30 ms, status about 5 times a second, a beat packet as each beat starts) and what it
 * does with what it hears (who is on the network, the tempo master handoff, sync and master commands).
 *
 * Two sides. The main loop owns the decks and publishes a copy after each change (lk_publish); the network side
 * (lk_step, lk_recv: the FM-1's network task, net.c, or the host simulator) reads the latest copy and never waits for
 * the main loop: a USB drive being read, a screen being drawn, the packets keep their time (outputs never wait). */
#pragma once
#include <stdint.h>
#include "deck.h"
#include "master.h"

#define LK_DECKS 2                       /* two players and the mixer (mixer.c) */
#define LK_PEERS 8

typedef void (*lk_send_fn)(uint32_t port, const uint8_t *b, uint32_t n, uint32_t ip);   /* ip 0: broadcast */

/* the main loop's side */
typedef struct {
    int ndecks;                          /* players announced, 1..4 */
    deck_t deck[LK_DECKS];
    int focus;                           /* the deck a command for "this player" goes to */
} lk_decks_t;
void lk_publish(const lk_decks_t *d);    /* after every change (cheap: a copy) */
void lk_set_address(uint32_t ip, const uint8_t mac[6]);   /* ip: first byte lowest (plat_wifi_ip); 0 = not on a network */
void lk_request_master(int deck);        /* our player wants the tempo master role (its MASTER button) */
int lk_grid_unused(uint32_t published);  /* 1: the network side no longer reads anything published before that */
uint32_t lk_published(void);

/* the network side */
void lk_step(uint32_t now_ms, lk_send_fn send);
void lk_recv(uint32_t port, const uint8_t *b, uint32_t n, uint32_t src_ip, uint32_t now_ms, lk_send_fn send);
void lk_running(int on);                 /* the network side runs (else grids are freed at once) */

/* what the network side found, for the screen (read without a lock: a value may be a step old) */
typedef struct {
    uint8_t number;
    uint8_t master, playing, conflict;   /* conflict: it announces one of our numbers */
    uint32_t ip, seen_ms;
    char name[21];
    double bpm;                          /* with pitch, 0 unknown */
    uint8_t beat_in_bar;
} lk_peer_t;
typedef struct {
    int local_master, remote_master, yielding_to, sync_number;
    lk_peer_t peer[LK_PEERS];
    uint32_t sent, heard;                /* datagrams */
    uint32_t last_beat_ms[LK_DECKS];     /* when each deck's last beat packet went out */
    int16_t sync_cmd[LK_DECKS];          /* a sync command for the deck: 1 on, -1 off, 0 none (the main loop clears it) */
} lk_view_t;
extern volatile lk_view_t lk_view;
