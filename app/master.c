/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The tempo master role (master.h): Foton's TempoMasterState in C, method for method. */
#include "master.h"

void master_init(master_t *m, int local_master)
{
    m->local_master = local_master;
    m->remote_master = m->yielding_to = 0;
    m->req_deck = m->req_from = m->yld_deck = m->yld_from = 0;
    m->sync_number = 1;
    m->largest_seen = 0;
}

void master_give_up(master_t *m)
{
    if (!m->local_master)
        return;
    m->local_master = 0;
    m->yielding_to = 0;
    m->sync_number = (m->largest_seen > m->sync_number ? m->largest_seen : m->sync_number) + 1;
}

master_out_t master_request(master_t *m, int deck)
{
    master_out_t o = {0, 0, 0};
    if (m->local_master == deck)
        return o;
    if (m->remote_master) {
        m->req_deck = deck;
        m->req_from = m->remote_master;
        o.kind = 1;
        o.from = deck;
        o.to = m->remote_master;
        return o;
    }
    if (m->local_master)
        master_give_up(m);               /* between our own players: at once */
    m->local_master = deck;
    m->req_deck = m->req_from = 0;
    return o;
}

master_out_t master_receive_request(master_t *m, int device)
{
    master_out_t o = {0, 0, 0};
    if (!m->local_master || device == m->local_master)
        return o;
    m->yielding_to = device;
    o.kind = 2;
    o.from = m->local_master;
    o.to = device;
    return o;
}

void master_receive_response(master_t *m, int device, int yielded)
{
    if (!m->req_deck || m->req_from != device)
        return;
    if (yielded) {
        m->yld_deck = m->req_deck;
        m->yld_from = m->req_from;
    }
    m->req_deck = m->req_from = 0;
}

void master_receive_status(master_t *m, int device, int is_master, int handoff_to, int sync_number, uint32_t ours)
{
    if (sync_number > m->largest_seen)
        m->largest_seen = sync_number;
    if (!is_master) {
        if (m->remote_master == device)
            m->remote_master = 0;
        return;
    }
    if (handoff_to > 0) {
        int to_ours = handoff_to < 32 && (ours >> handoff_to & 1u);
        if (to_ours && m->local_master != handoff_to) {   /* it names one of ours: take over */
            m->local_master = handoff_to;
            m->yielding_to = 0;
            m->yld_deck = m->yld_from = 0;
            m->req_deck = m->req_from = 0;
        }
        m->remote_master = to_ours ? 0 : device;
        return;
    }
    if (m->local_master)                 /* a plain master: two masters, we yield */
        master_give_up(m);
    m->remote_master = device;
    if (m->yld_from != device)
        m->yld_deck = m->yld_from = 0;
}

void master_take_over(master_t *m, int deck)
{
    if (m->yld_deck != deck)
        return;
    if (m->local_master && m->local_master != deck)
        master_give_up(m);
    m->local_master = deck;
    m->remote_master = 0;
    m->yld_deck = m->yld_from = 0;
}

void master_handed_over(master_t *m, int device)
{
    if (m->yielding_to != device)
        return;
    master_give_up(m);
    m->remote_master = device;
}

void master_offer(master_t *m, int device)
{
    if (!m->local_master || m->local_master == device || m->yielding_to)
        return;
    m->yielding_to = device;
}

void master_forget(master_t *m, int device)
{
    if (m->remote_master == device)
        m->remote_master = 0;
    if (m->yielding_to == device)
        m->yielding_to = 0;
    if (m->req_from == device)
        m->req_deck = m->req_from = 0;
    if (m->yld_from == device)
        m->yld_deck = m->yld_from = 0;
}
