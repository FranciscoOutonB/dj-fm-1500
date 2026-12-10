/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* dbsrv.c on a computer, over real TCP (tools/dbsrv_test.sh): the port query and the dbserver on QUERY_PORT and an
 * automatic port, a made-up track loaded (id 7: a 128 BPM grid of 6 min, a non-ASCII title, memory points, a
 * waveform, an .EXT's color waveform and song structure, given a piece at a time and not at once), until killed. As net.c does it: non-blocking sockets, select, a reply DB_CHUNK at a time. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <arpa/inet.h>
#include <sys/select.h>
#include <sys/socket.h>
#include "dbsrv.h"

static grid_t grid;
static uint32_t cues[3] = {1875, 60000, 120469};
static uint8_t wave[400];
static uint16_t db_port_used;
static uint8_t pwv5[24 + 2 * 1500], pssi[0x20 + 2 * 0x18];
static uint32_t ext_calls;

static void be_put(uint8_t *p, uint32_t v, int n)
{
    while (n--)
        p[n] = (uint8_t)v, v >>= 8;
}

static void make_ext(void)               /* PWV5: 1500 entries (i x 7); PSSI: two phrases, mood 1, unmasked */
{
    uint32_t i;
    memcpy(pwv5, "PWV5", 4);
    be_put(pwv5 + 4, 24, 4);
    be_put(pwv5 + 8, sizeof pwv5, 4);
    be_put(pwv5 + 12, 2, 4);
    be_put(pwv5 + 16, 1500, 4);
    for (i = 0; i < 1500u; i++)
        be_put(pwv5 + 24 + 2 * i, i * 7u, 2);
    memcpy(pssi, "PSSI", 4);
    be_put(pssi + 4, 0x20, 4);
    be_put(pssi + 8, sizeof pssi, 4);
    be_put(pssi + 0x0C, 0x18, 4);
    be_put(pssi + 0x10, 2, 2);
    be_put(pssi + 0x12, 1, 2);
    be_put(pssi + 0x1A, 768, 2);
    be_put(pssi + 0x20, 1, 2), be_put(pssi + 0x22, 1, 2), be_put(pssi + 0x24, 1, 2);
    be_put(pssi + 0x38, 2, 2), be_put(pssi + 0x3A, 65, 2), be_put(pssi + 0x3C, 2, 2);
}

/* as the FM-1's: from memory a piece at a time (at most 1000 bytes), every other call not there yet */
int db_ext(const void *who, const db_track_t *t, int s, uint32_t off, uint8_t *dst, uint32_t n)
{
    const uint8_t *b = s == DB_PWV5 ? pwv5 : pssi;
    uint32_t len = s == DB_PWV5 ? sizeof pwv5 : sizeof pssi;
    (void)who;
    if (t->id != 7 || s == DB_PWV3 || off >= len)
        return -1;
    if (ext_calls++ % 2u == 0)
        return 0;
    if (n > 1000u - off % 1000u)
        n = 1000u - off % 1000u;
    if (n > len - off)
        n = len - off;
    memcpy(dst, b + off, n);
    return (int)n;
}

int db_track(uint32_t id, db_track_t *t)
{
    if (id != 7)
        return 0;
    memset(t, 0, sizeof *t);
    t->title = "Ñandú — Acid Rain 🌧";
    t->artist = "Foton Decks";
    strcpy(t->key, "F#m");
    t->dur_s = 360;
    t->bpm100 = 12800;
    t->grid = &grid;
    t->cues = cues;
    t->ncues = 3;
    t->wave = wave;
    t->nwave = 400;
    t->id = 7;
    t->ext[DB_PWV3] = 100;               /* (a detail too: not given, the color one being there) */
    t->ext[DB_PWV5] = sizeof pwv5;
    t->ext[DB_PSSI] = sizeof pssi;
    return 1;
}
uint8_t db_device(void) { return 2; }

static int listen_on(uint16_t port)
{
    struct sockaddr_in a;
    int s = socket(AF_INET, SOCK_STREAM, 0), on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 4) < 0) {
        perror("dbsrv_test: listen");
        exit(1);
    }
    fcntl(s, F_SETFL, O_NONBLOCK);
    return s;
}

typedef struct {
    int fd;
    db_conn_t c;
    uint8_t out[DB_CHUNK];
    uint32_t out_n, out_at;
} conn_t;

int main(int argc, char **argv)
{
    conn_t conn[4];
    int ql, dl, i;
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    uint16_t qport = (uint16_t)(argc > 1 ? atoi(argv[1]) : 22523);
    signal(SIGPIPE, SIG_IGN);
    grid_constant(&grid, 128.0, 360);
    make_ext();
    for (i = 0; i < 400; i++)
        wave[i] = (uint8_t)((i % 32) | (i % 8) << 5);
    ql = listen_on(qport);
    dl = listen_on(0);
    getsockname(dl, (struct sockaddr *)&a, &al);
    db_port_used = ntohs(a.sin_port);
    db_listen_port = db_port_used;
    for (i = 0; i < 4; i++)
        conn[i].fd = -1;
    printf("dbsrv_test: query port %u, dbserver %u\n", qport, db_port_used);
    fflush(stdout);
    for (;;) {
        fd_set rd, wr;
        int top = ql > dl ? ql : dl;
        FD_ZERO(&rd);
        FD_ZERO(&wr);
        FD_SET(ql, &rd);
        FD_SET(dl, &rd);
        for (i = 0; i < 4; i++)
            if (conn[i].fd >= 0) {
                FD_SET(conn[i].fd, &rd);
                FD_SET(conn[i].fd, &wr);
                if (conn[i].fd > top)
                    top = conn[i].fd;
            }
        struct timeval tv = {0, 2000};
        select(top + 1, &rd, &wr, 0, &tv);
        for (int l = 0; l < 2; l++) {
            int ls = l ? dl : ql, fd;
            if (!FD_ISSET(ls, &rd) || (fd = accept(ls, 0, 0)) < 0)
                continue;
            for (i = 0; i < 4 && conn[i].fd >= 0; i++)
                ;
            if (i == 4) {
                close(fd);
                continue;
            }
            fcntl(fd, F_SETFL, O_NONBLOCK);
            conn[i].fd = fd;
            conn[i].out_n = conn[i].out_at = 0;
            db_open(&conn[i].c, !l);
        }
        for (i = 0; i < 4; i++) {
            conn_t *k = &conn[i];
            uint8_t b[128];
            ssize_t n;
            if (k->fd < 0)
                continue;
            if (FD_ISSET(k->fd, &rd)) {
                n = recv(k->fd, b, sizeof b, 0);
                if (n == 0 || (n < 0 && errno != EAGAIN) || (n > 0 && db_in(&k->c, b, (uint32_t)n) < 0)) {
                    close(k->fd);
                    k->fd = -1;
                    continue;
                }
            }
            for (;;) {
                if (k->out_at == k->out_n) {
                    k->out_at = 0;
                    k->out_n = db_out(&k->c, k->out);
                    if (!k->out_n) {
                        db_in(&k->c, 0, 0);   /* (a request waiting behind the reply) */
                        k->out_n = db_out(&k->c, k->out);
                    }
                    if (!k->out_n)
                        break;
                }
                n = send(k->fd, k->out + k->out_at, k->out_n - k->out_at, 0);
                if (n <= 0)
                    break;
                k->out_at += (uint32_t)n;
            }
            if (db_finished(&k->c) && k->out_at == k->out_n) {
                close(k->fd);
                k->fd = -1;
            }
        }
    }
}
