/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The players' datagrams on the FM-1 (fm1.toml net: built apart, with lwIP's headers): one task (plat_net_task) with
 * the three Pro DJ Link ports, 50000 (keep-alives), 50001 (beats, position, commands), 50002 (status), and the
 * dbserver's two (TCP 12523, 1051: dbsrv.h, what other devices ask about the tracks loaded here). It reads what
 * comes in and runs link.c's step about every 2 ms; the main loop's decks reach it through lk_publish, so a USB drive
 * being read or a screen being drawn never holds a packet back (link.h). Sends go to the subnet's broadcast
 * address (as the players' do; a router's other segments never hear them: the FM-1 and the rest on one network). */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "lwip/sockets.h"
#include "lwip/netif.h"
#include "plat.h"
#include "link.h"
#include "dbsrv.h"

static int sock[3] = {-1, -1, -1};      /* 50000, 50001, 50002 */

/* the dbserver (dbsrv.h): the port query's and the dbserver's listening sockets, and the clients (on the heap while
 * connected). Never a wait: recv and send with MSG_DONTWAIT, a reply DB_CHUNK at a time as the socket takes it */
#define DB_CONNS 3
static int db_ls[2] = {-1, -1};          /* DB_QUERY_PORT, DB_PORT */
typedef struct {
    int fd;
    uint32_t since, out_n, out_at;
    uint8_t out[DB_CHUNK];
    db_conn_t c;
} db_client_t;
static db_client_t *dbc[DB_CONNS];
static volatile int started;
static volatile uint32_t net_errs;

static int open_port(uint16_t port)
{
    struct sockaddr_in a;
    int s = socket(AF_INET, SOCK_DGRAM, 0), on = 1;
    if (s < 0)
        return -1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&a, 0, sizeof a);
    a.sin_len = sizeof a;
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) {
        closesocket(s);
        return -1;
    }
    return s;
}

static uint32_t broadcast(void)          /* (network order) */
{
    struct netif *n = netif_default;
    if (n && ip4_addr_get_u32(netif_ip4_addr(n)))
        return ip4_addr_get_u32(netif_ip4_addr(n)) | ~ip4_addr_get_u32(netif_ip4_netmask(n));
    return 0xFFFFFFFFu;
}

static int db_listen(uint16_t port)
{
    struct sockaddr_in a;
    int s = socket(AF_INET, SOCK_STREAM, 0), on = 1;
    if (s < 0)
        return -1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&a, 0, sizeof a);
    a.sin_len = sizeof a;
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 2) < 0) {
        closesocket(s);
        return -1;
    }
    return s;
}

static void db_close(int i)
{
    closesocket(dbc[i]->fd);
    free(dbc[i]);
    dbc[i] = 0;
}

static void db_fds(fd_set *rd, fd_set *wr, int *top)   /* what select watches */
{
    int i;
    for (i = 0; i < 2; i++)
        if (db_ls[i] >= 0) {
            FD_SET(db_ls[i], rd);
            if (db_ls[i] > *top)
                *top = db_ls[i];
        }
    for (i = 0; i < DB_CONNS; i++)
        if (dbc[i]) {
            FD_SET(dbc[i]->fd, rd);
            if (dbc[i]->out_at < dbc[i]->out_n)
                FD_SET(dbc[i]->fd, wr);
            if (dbc[i]->fd > *top)
                *top = dbc[i]->fd;
        }
}

static void db_serve(fd_set *rd, fd_set *wr, int ready)
{
    int i, l;
    uint32_t now = plat_ms();
    (void)wr;
    for (l = 0; l < 2; l++) {            /* a new client */
        int fd;
        if (db_ls[l] < 0 || !ready || !FD_ISSET(db_ls[l], rd))
            continue;
        fd = accept(db_ls[l], 0, 0);
        if (fd < 0)
            continue;
        for (i = 0; i < DB_CONNS && dbc[i]; i++)
            ;
        if (i == DB_CONNS || !(dbc[i] = (db_client_t *)malloc(sizeof(db_client_t)))) {
            closesocket(fd);
            continue;
        }
        dbc[i]->fd = fd;
        dbc[i]->since = now;
        dbc[i]->out_n = dbc[i]->out_at = 0;
        db_open(&dbc[i]->c, l == 0);
    }
    for (i = 0; i < DB_CONNS; i++) {
        db_client_t *k = dbc[i];
        uint8_t b[96];
        int n;
        if (!k)
            continue;
        if (ready && FD_ISSET(k->fd, rd)) {
            n = recv(k->fd, b, sizeof b, MSG_DONTWAIT);
            if (n == 0 || (n > 0 && db_in(&k->c, b, (uint32_t)n) < 0)) {
                db_close(i);
                continue;
            }
            if (n > 0)
                k->since = now;
        }
        for (;;) {                       /* as much of the reply as the socket takes now */
            if (k->out_at == k->out_n) {
                k->out_at = 0;
                k->out_n = db_out(&k->c, k->out);
                if (!k->out_n) {
                    db_in(&k->c, b, 0);  /* (a request that waited behind the reply) */
                    k->out_n = db_out(&k->c, k->out);
                }
                if (!k->out_n)
                    break;
            }
            n = send(k->fd, k->out + k->out_at, k->out_n - k->out_at, MSG_DONTWAIT);
            if (n <= 0)
                break;
            k->out_at += (uint32_t)n;
            k->since = now;
        }
        if ((db_finished(&k->c) && k->out_at == k->out_n) || (uint32_t)(now - k->since) > 30000u)
            db_close(i);                 /* (done, or 30 s without a word: as the players' timeout) */
    }
}

static void send_fn(uint32_t port, const uint8_t *b, uint32_t n, uint32_t ip)
{
    struct sockaddr_in a;
    int s = sock[port - 50000u];
    if (s < 0)
        return;
    memset(&a, 0, sizeof a);
    a.sin_len = sizeof a;
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = ip ? ip : broadcast();   /* (ip: first byte lowest, as lwIP keeps it) */
    if (sendto(s, b, n, 0, (struct sockaddr *)&a, sizeof a) < 0)
        net_errs++;
}

static void run(void *p)
{
    static uint8_t buf[0x220];
    uint32_t retry_ms = 0;
    int i;
    (void)p;
    for (i = 0; i < 3; i++)
        sock[i] = open_port((uint16_t)(50000 + i));
    db_ls[0] = db_listen(DB_QUERY_PORT);
    db_ls[1] = db_listen(DB_PORT);
    lk_running(1);
    for (;;) {
        fd_set rd, wr;
        struct timeval tv = {0, 2000};
        int top = -1, ready = 0;
        FD_ZERO(&rd);
        FD_ZERO(&wr);
        for (i = 0; i < 3; i++)
            if (sock[i] >= 0) {
                FD_SET(sock[i], &rd);
                if (sock[i] > top)
                    top = sock[i];
            }
        db_fds(&rd, &wr, &top);
        if (top >= 0 && (ready = select(top + 1, &rd, &wr, 0, &tv)) > 0) {
            for (i = 0; i < 3; i++) {
                struct sockaddr_in from;
                socklen_t fl = sizeof from;
                int n;
                if (sock[i] < 0 || !FD_ISSET(sock[i], &rd))
                    continue;
                n = recvfrom(sock[i], buf, sizeof buf, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
                if (n > 0)
                    lk_recv((uint32_t)(50000 + i), buf, (uint32_t)n, from.sin_addr.s_addr, plat_ms(), send_fn);
            }
        } else if (top < 0) {
            struct timeval t2 = {0, 2000};
            select(0, 0, 0, 0, &t2);     /* (no socket: wait anyway) */
        }
        if ((uint32_t)(plat_ms() - retry_ms) > 1000u) {   /* a socket that would not open: again, once a second */
            retry_ms = plat_ms();
            for (i = 0; i < 3; i++)
                if (sock[i] < 0)
                    sock[i] = open_port((uint16_t)(50000 + i));
            for (i = 0; i < 2; i++)
                if (db_ls[i] < 0)
                    db_ls[i] = db_listen(i ? DB_PORT : DB_QUERY_PORT);
        }
        db_serve(&rd, &wr, ready > 0);   /* (before the step: the decks' copy it reads is the one the step kept) */
        lk_step(plat_ms(), send_fn);
    }
}

/* main loop: once connected, the task starts (it stays: the sockets wait out an address change) */
int net_start(void)
{
    if (started)
        return 0;
    if (plat_net_task(run, 0, "djlink"))
        return -1;
    started = 1;
    return 0;
}
uint32_t net_errors(void) { return net_errs; }
