/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The tempo master role among our players and the rest of the network: Foton's TempoMasterState
 * (Sources/FotonCore/DJLinkControl.swift) in C. The handoff "dance": ask the current master (0x26), it agrees (0x27)
 * and names us in M_h, we start reporting master, it lets go and bumps its Sync_n. */
#pragma once
#include <stdint.h>

typedef struct {
    int local_master;                    /* which of our players is master, 0 none */
    int remote_master;                   /* another device reporting master, 0 none */
    int yielding_to;                     /* M_h of our master, 0 none */
    int req_deck, req_from;              /* our player waiting for the remote master to agree (0 none) */
    int yld_deck, yld_from;              /* the remote master agreed (0 none) */
    int sync_number;
    int largest_seen;
} master_t;

/* what to send because of a change: a request from our player to the master, or our master's yes */
typedef struct {
    int kind;                            /* 0 none, 1 request (from -> to, 0x26), 2 response (from -> to, 0x27, yes) */
    int from, to;
} master_out_t;

void master_init(master_t *m, int local_master);
master_out_t master_request(master_t *m, int deck);
master_out_t master_receive_request(master_t *m, int device);
void master_receive_response(master_t *m, int device, int yielded);
/* ours: bit n = player n is one of ours */
void master_receive_status(master_t *m, int device, int is_master, int handoff_to, int sync_number, uint32_t ours);
void master_take_over(master_t *m, int deck);
void master_handed_over(master_t *m, int device);
void master_give_up(master_t *m);
void master_offer(master_t *m, int device);
void master_forget(master_t *m, int device);
