/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The players on the network (link.h): DeckRig.tick and its receive side, for up to four "DJ-FM 1500" players. */
#include <string.h>
#include "link.h"
#include "djl.h"

#ifdef PLAT_HOST
#define LK_BARRIER() __sync_synchronize()
#else
#define LK_BARRIER() __asm__ volatile("" ::: "memory")   /* (one core runs both sides: a compiler barrier is enough) */
#endif

/* the published decks: a sequence lock (odd while the main loop writes) */
static volatile uint32_t pub_seq;
static lk_decks_t pub;
static volatile uint32_t done_seq;       /* the network side finished a step with this copy (or a later one) */
static volatile int net_on;
static volatile uint32_t own_ip;
static uint8_t own_mac[6];
static volatile int mb_master;           /* lk_request_master's mailbox */

volatile lk_view_t lk_view;

void lk_publish(const lk_decks_t *d)
{
    pub_seq++;
    LK_BARRIER();
    pub = *d;
    LK_BARRIER();
    pub_seq++;
}
uint32_t lk_published(void) { return pub_seq; }
int lk_grid_unused(uint32_t published) { return !net_on || (int32_t)(done_seq - published) >= 0; }
void lk_running(int on) { net_on = on; }
void lk_request_master(int deck) { mb_master = deck; }

void lk_set_address(uint32_t ip, const uint8_t mac[6])
{
    memcpy(own_mac, mac, 6);
    own_ip = ip;
}

/* the network side's own state */
static lk_decks_t cur;
static uint32_t cur_seq;
static int last_beat[LK_DECKS];
static uint32_t seen_gen[LK_DECKS];
static master_t mst;
static int mst_ready;
static uint32_t next_ka, next_tick, ticks, yielding_since, last_handoff_check;
static uint8_t buf[DJL_MAX_LEN];

static void take_copy(void)
{
    uint32_t s;
    int tries;
    for (tries = 0; tries < 50; tries++) {
        s = pub_seq;
        LK_BARRIER();
        if (s & 1u)
            continue;
        cur = pub;
        LK_BARRIER();
        if (pub_seq == s) {
            cur_seq = s;
            return;
        }
    }
}

static uint32_t ours_mask(void)
{
    uint32_t m = 0;
    int i;
    for (i = 0; i < cur.ndecks && i < LK_DECKS; i++)
        m |= 1u << cur.deck[i].number;
    return m;
}

static deck_t *ours(int n)
{
    int i;
    for (i = 0; i < cur.ndecks && i < LK_DECKS; i++)
        if (cur.deck[i].number == n)
            return &cur.deck[i];
    return 0;
}

static void view_master(void)
{
    lk_view.local_master = mst.local_master;
    lk_view.remote_master = mst.remote_master;
    lk_view.yielding_to = mst.yielding_to;
    lk_view.sync_number = mst.sync_number;
}

static volatile lk_peer_t *peer(int number, uint32_t now, int make)
{
    int i, old = 0;
    for (i = 0; i < LK_PEERS; i++)
        if (lk_view.peer[i].number == number)
            return &lk_view.peer[i];
    if (!make)
        return 0;
    for (i = 0; i < LK_PEERS; i++) {
        if (!lk_view.peer[i].number) {
            old = i;
            break;
        }
        if (now - lk_view.peer[i].seen_ms > now - lk_view.peer[old].seen_ms)
            old = i;
    }
    memset((void *)&lk_view.peer[old], 0, sizeof lk_view.peer[old]);
    lk_view.peer[old].number = (uint8_t)number;
    return &lk_view.peer[old];
}

static void send_ctl(lk_send_fn send, master_out_t o)
{
    volatile lk_peer_t *p;
    if (!o.kind)
        return;
    p = peer(o.to, 0, 0);
    if (!p || !p->ip)
        return;
    send(DJL_PORT_BEAT, buf, djl_enc_control(buf, o.kind == 1 ? DJL_HANDOFF_REQUEST : DJL_HANDOFF_RESPONSE, o.from, 1,
                                             DJL_NAME), p->ip);
    lk_view.sent++;
}

void lk_step(uint32_t now, lk_send_fn send)
{
    deck_shared_t sh;
    double t = (double)now / 1000;
    int i, m;
    uint32_t ip = own_ip;
    take_copy();
    if (!mst_ready) {
        master_init(&mst, 0);
        mst_ready = 1;
        next_tick = next_ka = now;
    }
    for (i = 0; i < cur.ndecks && i < LK_DECKS; i++)
        if (seen_gen[i] != cur.deck[i].gen) {   /* a new track: its beats counted again */
            seen_gen[i] = cur.deck[i].gen;
            last_beat[i] = 0;
        }
    if (mst.local_master && !ours(mst.local_master))
        master_give_up(&mst);            /* (fewer decks now) */
    if ((m = mb_master) != 0) {
        mb_master = 0;
        send_ctl(send, master_request(&mst, m));
    }
    if (mst.yielding_to && yielding_since && now - yielding_since > 2000u) {
        master_handed_over(&mst, mst.yielding_to);   /* it never asserted itself where we could hear: it's master */
        yielding_since = 0;
    }
    if (now - last_handoff_check >= 300u) {   /* our stopped master hands over to one of ours that plays */
        deck_t *md = ours(mst.local_master);
        last_handoff_check = now;
        if (md && !md->playing)
            for (i = 0; i < cur.ndecks; i++)
                if (cur.deck[i].playing && cur.deck[i].number != md->number) {
                    master_request(&mst, cur.deck[i].number);
                    break;
                }
        for (i = 0; i < LK_PEERS; i++)   /* forget who went quiet for 5 s */
            if (lk_view.peer[i].number && now - lk_view.peer[i].seen_ms > 5000u) {
                master_forget(&mst, lk_view.peer[i].number);
                lk_view.peer[i].number = 0;
            }
    }
    view_master();
    sh.master_deck = mst.local_master;
    sh.handoff_to = mst.yielding_to ? mst.yielding_to : -1;
    sh.sync_number = mst.sync_number;
    if (ip) {
        uint8_t ipb[4] = {(uint8_t)ip, (uint8_t)(ip >> 8), (uint8_t)(ip >> 16), (uint8_t)(ip >> 24)};
        if ((int32_t)(now - next_ka) >= 0) {    /* keep-alives first: listeners learn our address before a status */
            next_ka = now + 1500u;
            for (i = 0; i < cur.ndecks; i++) {
                uint8_t mac[6];
                memcpy(mac, own_mac, 6);
                mac[5] = (uint8_t)(mac[5] + cur.deck[i].number);   /* a MAC of its own for each player */
                send(DJL_PORT_ANNOUNCE, buf, djl_keepalive(buf, DJL_NAME, cur.deck[i].number, mac, ipb, 1), 0);
                lk_view.sent++;
            }
        }
        for (i = 0; i < cur.ndecks; i++) {     /* a beat packet as soon as a beat starts */
            djl_beat_t b;
            if (cur.deck[i].rekordbox_id && deck_beat(&cur.deck[i], t, &last_beat[i], &b)) {
                send(DJL_PORT_BEAT, buf, djl_enc_beat(buf, &b, DJL_NAME), 0);
                lk_view.sent++;
                lk_view.last_beat_ms[i] = now;
            }
        }
        if ((int32_t)(now - next_tick) >= 0) {  /* the 30 ms tick: precise position; status every 7th */
            next_tick += 30u;
            if ((int32_t)(now - next_tick) >= 0)
                next_tick = now + 30u;       /* (a late step: no catching up in a burst) */
            ticks++;
            for (i = 0; i < cur.ndecks; i++) {
                if (cur.deck[i].rekordbox_id) {
                    djl_position_t p;
                    deck_position_pkt(&cur.deck[i], t, &p);
                    send(DJL_PORT_BEAT, buf, djl_enc_position(buf, &p, DJL_NAME), 0);
                    lk_view.sent++;
                }
                if (ticks % 7u == 0) {
                    djl_status_t s;
                    deck_status(&cur.deck[i], t, &sh, &s);
                    send(DJL_PORT_STATUS, buf, djl_enc_status(buf, &s, DJL_NAME), 0);
                    lk_view.sent++;
                }
            }
        }
    }
    LK_BARRIER();
    done_seq = cur_seq;
}

void lk_recv(uint32_t port, const uint8_t *b, uint32_t n, uint32_t src, uint32_t now, lk_send_fn send)
{
    djl_packet_t p;
    volatile lk_peer_t *q;
    uint32_t mask = ours_mask();
    int dev = n > 0x21u ? b[0x21] : 0, kind;
    (void)port;
    if (!mst_ready)
        return;
    kind = djl_parse(b, n, &p);
    if (kind == DJL_ANNOUNCE)
        dev = p.u.ann.number;
    if (src == own_ip && dev < 32 && (mask >> dev & 1u))
        return;                          /* our own, heard back */
    lk_view.heard++;
    switch (kind) {
    case DJL_ANNOUNCE:
        if (!(q = peer(dev, now, 1)))
            return;
        q->ip = src;
        q->seen_ms = now;
        q->conflict = (uint8_t)(dev < 32 && (mask >> dev & 1u));
        memcpy((void *)q->name, p.u.ann.name, sizeof p.u.ann.name);
        return;
    case DJL_STATUS:
        if (dev < 1 || dev > 6)
            return;
        if ((q = peer(dev, now, 1)) != 0) {
            q->ip = src;
            q->seen_ms = now;
            q->master = p.u.st.master;
            q->playing = p.u.st.playing;
            q->bpm = p.u.st.has_bpm ? p.u.st.bpm * (1 + p.u.st.pitch / 100) : 0;
            q->beat_in_bar = (uint8_t)p.u.st.beat_in_bar;
            if (!q->name[0])
                memcpy((void *)q->name, p.u.st.name, sizeof p.u.st.name);
        }
        master_receive_status(&mst, dev, p.u.st.master, p.u.st.handoff_to, p.u.st.sync_number, mask);
        view_master();
        return;
    case DJL_BEAT:
        if (dev >= 1 && dev <= 6 && (q = peer(dev, now, 1)) != 0) {
            q->seen_ms = now;
            q->beat_in_bar = (uint8_t)p.u.beat.beat_in_bar;
            q->bpm = p.u.beat.bpm * (1 + p.u.beat.pitch / 100);
        }
        return;
    case DJL_CONTROL: {
        int target = cur.focus && ours(cur.focus) ? cur.focus : cur.ndecks ? cur.deck[0].number : 1;
        if ((q = peer(p.u.ctl.from, now, 1)) != 0) {
            q->ip = src;
            q->seen_ms = now;
        }
        switch (p.u.ctl.what) {
        case DJL_HANDOFF_REQUEST: {
            master_out_t o = master_receive_request(&mst, p.u.ctl.from);
            send_ctl(send, o);
            if (o.kind)
                yielding_since = now ? now : 1u;
            break;
        }
        case DJL_HANDOFF_RESPONSE:
            master_receive_response(&mst, p.u.ctl.from, p.u.ctl.yielded);
            if (mst.yld_deck)
                master_take_over(&mst, mst.yld_deck);   /* report master now: it lets go when it sees us */
            break;
        case DJL_BECOME_MASTER:
            send_ctl(send, master_request(&mst, target));
            break;
        case DJL_SYNC_ON:
        case DJL_SYNC_OFF: {
            int i;
            for (i = 0; i < cur.ndecks; i++)
                if (cur.deck[i].number == target)
                    lk_view.sync_cmd[i] = (int16_t)(p.u.ctl.what == DJL_SYNC_ON ? 1 : -1);
            break;
        }
        }
        view_master();
        return;
    }
    default:
        return;
    }
}
