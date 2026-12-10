/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* The players' dbserver (dbsrv.h): Foton's DBServerHost.respond and DBEncode, a piece at a time. */
#include <string.h>
#include "dbsrv.h"

#define DB_MAGIC 0x872349AEu
uint16_t db_listen_port = DB_PORT;
enum { J_NONE, J_SMALL, J_MENU, J_BLOB };
enum { B_GRID = 1, B_ECUES, B_OCUES, B_PREVIEW, B_EMPTY, B_DETAIL, B_PWV5, B_PSSI };
#define TAG_EXT 0x00545845u                /* (fourccs as numbers, the bytes reversed: "EXT", "PWV5", "PSSI") */
#define TAG_PWV5 0x35565750u
#define TAG_PSSI 0x49535350u

/* ------------------------------------------------------------------- writing --- */
typedef struct {
    uint8_t *p;
    uint32_t n;
} db_w_t;

static void w_be(db_w_t *w, uint32_t v, int size)
{
    while (size--)
        w->p[w->n++] = (uint8_t)(v >> (8 * size));
}
static void w_n4(db_w_t *w, uint32_t v) { w->p[w->n++] = 0x11; w_be(w, v, 4); }
static void w_n2(db_w_t *w, uint32_t v) { w->p[w->n++] = 0x10; w_be(w, v, 2); }
static void w_n1(db_w_t *w, uint32_t v) { w->p[w->n++] = 0x0F; w_be(w, v, 1); }

/* UTF-8 to UTF-16 code units (a bad byte: U+FFFD); out 0: only counted */
static uint32_t utf16(const char *s, uint8_t *out)
{
    const uint8_t *u = (const uint8_t *)s;
    uint32_t n = 0;
    while (*u) {
        uint32_t c = *u++, more = 0;
        if (c >= 0xF0u && c < 0xF8u)
            c &= 7u, more = 3;
        else if (c >= 0xE0u)
            c &= 15u, more = 2;
        else if (c >= 0xC0u)
            c &= 31u, more = 1;
        else if (c >= 0x80u)
            c = 0xFFFDu;
        while (more--) {
            if ((*u & 0xC0u) != 0x80u) {
                c = 0xFFFDu;
                break;
            }
            c = c << 6 | (*u++ & 0x3Fu);
        }
        if (c >> 16) {                   /* (a pair: shifts, not a 0x10000 literal the build check flags) */
            c -= 1u << 16;
            if (out) {
                out[2 * n] = (uint8_t)(0xD8u | (c >> 18 & 3u)), out[2 * n + 1] = (uint8_t)(c >> 10);
                out[2 * n + 2] = (uint8_t)(0xDCu | (c >> 8 & 3u)), out[2 * n + 3] = (uint8_t)c;
            }
            n += 2;
        } else {
            if (out)
                out[2 * n] = (uint8_t)(c >> 8), out[2 * n + 1] = (uint8_t)c;
            n++;
        }
    }
    return n;
}

static void w_str(db_w_t *w, const char *s)   /* a string field: UTF-16 big-endian, ended by a 0 unit */
{
    uint32_t n = utf16(s, 0);
    w->p[w->n++] = 0x26;
    w_be(w, n + 1u, 4);
    utf16(s, w->p + w->n);
    w->n += 2u * n;
    w_be(w, 0, 2);
}

/* a message's head: magic, transaction, type, the arguments' count and their kinds (2 string, 3 blob, 6 number) */
static void w_head(db_w_t *w, uint32_t tx, uint32_t type, const char *kinds)
{
    uint32_t i, n = (uint32_t)strlen(kinds);
    w_n4(w, DB_MAGIC);
    w_n4(w, tx);
    w_n2(w, type);
    w_n1(w, n);
    w->p[w->n++] = 0x14;
    w_be(w, 12, 4);
    for (i = 0; i < 12u; i++)
        w->p[w->n++] = (uint8_t)(i < n ? kinds[i] - '0' : 0);
}

/* ------------------------------------------------------------------- reading --- */
/* one request from in: its type, transaction and number arguments (at most 12). Bytes used; 0 not all here; -1 bad */
static int r_field(const uint8_t *b, uint32_t n, uint32_t *at, uint32_t *v)
{
    uint32_t i = *at, k, len;
    if (i >= n)
        return 0;
    switch (b[i]) {
    case 0x0F: len = 1; break;
    case 0x10: len = 2; break;
    case 0x11: len = 4; break;
    case 0x14:
    case 0x26:
        if (i + 5u > n)
            return 0;
        len = (uint32_t)b[i + 1] << 24 | (uint32_t)b[i + 2] << 16 | (uint32_t)b[i + 3] << 8 | b[i + 4];
        if (b[i] == 0x26)
            len *= 2u;
        if (len > 200u)
            return -1;
        if (i + 5u + len > n)
            return 0;
        *v = 0;
        *at = i + 5u + len;
        return 1;
    default:
        return -1;
    }
    if (i + 1u + len > n)
        return 0;
    for (*v = 0, k = 0; k < len; k++)
        *v = *v << 8 | b[i + 1u + k];
    *at = i + 1u + len;
    return 1;
}

static int r_message(const uint8_t *b, uint32_t n, uint32_t *tx, uint32_t *type, uint32_t arg[12])
{
    uint32_t at = 0, v, count, i, tags_at;
    int r;
#define FIELD(dst)                                   \
    do {                                             \
        if ((r = r_field(b, n, &at, &v)) <= 0)       \
            return r;                                \
        dst = v;                                     \
    } while (0)
    FIELD(v);
    if (v != DB_MAGIC)
        return -1;
    FIELD(*tx);
    FIELD(*type);
    FIELD(count);
    if (at >= n)
        return 0;
    if (b[at] != 0x14)
        return -1;
    tags_at = at + 5u;
    FIELD(v);
    if (count > 12u || at - tags_at < count)
        return -1;
    for (i = 0; i < count; i++) {
        uint8_t tag = b[tags_at + i];
        if (tag == 3 && i > 0 && arg[i - 1] == 0) {   /* (an empty blob is left out after its length) */
            arg[i] = 0;
            continue;
        }
        FIELD(arg[i]);
    }
#undef FIELD
    return (int)at;
}

/* ------------------------------------------------------------------ the replies --- */
void db_open(db_conn_t *c, int query)
{
    memset(c, 0, sizeof *c);
    c->query = (uint8_t)query;
}

int db_finished(const db_conn_t *c) { return c->done && c->job == J_NONE; }

static uint32_t blob_len(const db_conn_t *c, const db_track_t *t, int kind)
{
    switch (kind) {
    case B_GRID: return 20u + 16u * (t->grid ? t->grid->n : 0u);
    case B_ECUES: return 0x5Au * t->ncues;
    case B_OCUES: return 36u * t->ncues;
    case B_PREVIEW: return t->wave ? 800u : 0u;
    case B_DETAIL: return t->ext[DB_PWV3] ? 19u + t->ext[DB_PWV3] : 0u;   /* (19 bytes before the entries) */
    case B_PWV5: return t->ext[DB_PWV5] ? 4u + t->ext[DB_PWV5] : 0u;      /* (the section's length, then it) */
    case B_PSSI: return t->ext[DB_PSSI] ? 4u + t->ext[DB_PSSI] : 0u;
    default: (void)c; return 0;
    }
}

static void start(db_conn_t *c, uint32_t tx, uint32_t type, uint32_t arg[12])
{
    db_track_t t;
    int kind = 0;
    c->tx = tx;
    c->rtype = (uint16_t)type;
    c->part = 0;
    c->job = J_SMALL;
    c->id = 0;
    switch (type) {
    case 0x0000: return;                 /* setup */
    case 0x0100: c->done = 1; c->job = J_NONE; return;   /* (the client leaves) */
    case 0x2002: c->id = arg[1]; break;  /* a track's metadata: how many items */
    case 0x3000:                         /* the menu */
        c->id = c->menu_id;
        if (db_track(c->id, &t))
            c->job = J_MENU;
        return;
    case 0x2204: kind = B_GRID; c->id = arg[1]; break;
    case 0x2B04: kind = B_ECUES; c->id = arg[1]; break;
    case 0x2104: kind = B_OCUES; c->id = arg[1]; break;
    case 0x2004: kind = B_PREVIEW; c->id = arg[2]; break;
    case 0x2904: kind = B_DETAIL; c->id = arg[1]; break;
    case 0x2C04:                         /* an analysis file's section: the .EXT's color waveform or structure */
        c->id = arg[1];
        kind = arg[3] != TAG_EXT ? B_EMPTY : arg[2] == TAG_PWV5 ? B_PWV5 : arg[2] == TAG_PSSI ? B_PSSI : B_EMPTY;
        break;
    default: return;                     /* (missing) */
    }
    if (!db_track(c->id, &t)) {
        c->id = 0;
        return;
    }
    if (type == 0x2002) {
        c->menu_id = c->id;
        return;
    }
    if (kind == B_DETAIL && (!t.ext[DB_PWV3] || t.ext[DB_PWV5])) {   /* (the color one instead: half the bytes) */
        c->id = 0;
        return;
    }
    if ((kind == B_PWV5 || kind == B_PSSI) && !blob_len(c, &t, kind))
        kind = B_EMPTY;
    if (kind == B_PREVIEW && !t.wave) {
        c->id = 0;
        return;
    }
    c->job = J_BLOB;
    c->count = kind;                     /* (the blob's kind, kept in count until the head is written) */
    c->blen = blob_len(c, &t, kind);
    c->boff = 0;
}

/* a blob's bytes off .. off + n, made from the track (gone meanwhile: zeros) */
static void body(const db_conn_t *c, int kind, uint32_t off, uint8_t *dst, uint32_t n)
{
    db_track_t t;
    uint32_t i;
    memset(dst, 0, n);
    if (!db_track(c->id, &t) || blob_len(c, &t, kind) != c->blen)
        return;
    for (i = 0; i < n; i++) {
        uint32_t o = off + i, e, k;
        uint8_t v = 0;
        switch (kind) {
        case B_GRID:
            if (o < 20u)
                break;
            e = (o - 20u) / 16u, k = (o - 20u) % 16u;
            if (k < 2u)
                v = (uint8_t)(k ? 0 : grid_bar(t.grid, e));
            else if (k < 4u) {
                uint32_t b = (uint32_t)(grid_bpm(t.grid, e) * 100 + 0.5);
                v = (uint8_t)(b >> (8 * (k - 2u)));
            } else if (k < 8u)
                v = (uint8_t)(grid_time(t.grid, e) >> (8 * (k - 4u)));
            break;
        case B_ECUES:
            e = o / 0x5Au, k = o % 0x5Au;
            if (k < 4u)
                v = (uint8_t)(0x5Au >> (8 * k));
            else if (k == 6u)
                v = 1;                   /* a memory point */
            else if (k >= 12u && k < 16u)
                v = (uint8_t)(t.cues[e] >> (8 * (k - 12u)));
            else if (k >= 16u && k < 20u)
                v = 0xFF;                /* (no loop end) */
            else if (k == 0x48u)
                v = 2;                   /* (the name: just its 0) */
            break;
        case B_OCUES:
            e = o / 36u, k = o % 36u;
            if (k == 1u)
                v = 1;
            else if (k >= 12u && k < 16u)
                v = (uint8_t)(t.cues[e] * 3u / 20u >> (8 * (k - 12u)));   /* (half frames: ms x 150 / 1000) */
            break;
        case B_PREVIEW:
            e = o / 2u;
            v = (uint8_t)(e < t.nwave ? (o & 1u ? t.wave[e] >> 5 : t.wave[e] & 0x1Fu) : 0);
            break;
        }
        dst[i] = v;
    }
}

/* an .EXT section's blob, off .. (at most n bytes): how many made, 0 not read from the drive yet */
static uint32_t body_ext(const db_conn_t *c, int kind, uint32_t off, uint8_t *dst, uint32_t n)
{
    db_track_t t;
    uint32_t pre = kind == B_DETAIL ? 19u : 4u, i = 0;
    int s = kind == B_DETAIL ? DB_PWV3 : kind == B_PWV5 ? DB_PWV5 : DB_PSSI, r;
    if (!db_track(c->id, &t) || blob_len(c, &t, kind) != c->blen) {
        memset(dst, 0, n);               /* (gone meanwhile: zeros) */
        return n;
    }
    for (; off + i < pre && i < n; i++)  /* the bytes before the section's */
        dst[i] = (uint8_t)(pre == 4u ? t.ext[s] >> (8u * (3u - (off + i))) : 0u);
    if (i)
        return i;
    r = db_ext(c, &t, s, off - pre, dst, n);
    if (r < 0) {
        memset(dst, 0, n);
        return n;
    }
    return (uint32_t)r;
}

static void menu_item(db_w_t *w, uint32_t tx, uint32_t type, const char *label, uint32_t value)
{
    w_head(w, tx, 0x4101, "666262666666");
    w_n4(w, 0);
    w_n4(w, value);
    w_n4(w, utf16(label, 0) * 2u + 2u);
    w_str(w, label);
    w_n4(w, 2);
    w_str(w, "");
    w_n4(w, type);
    w_n4(w, 0);
    w_n4(w, 0);                          /* (no artwork) */
    w_n4(w, 0);
    w_n4(w, 0);
    w_n4(w, 0);
}

static const uint16_t BLOB_TYPE[] = {0, 0x4602, 0x4E02, 0x4702, 0x4402, 0x4F02, 0x4A02, 0x4F02, 0x4F02};

uint32_t db_out(db_conn_t *c, uint8_t dst[DB_CHUNK])
{
    db_w_t w = {dst, 0};
    db_track_t t;
    if (c->query) {                      /* the port query: two bytes, then done */
        if (c->job != J_SMALL)
            return 0;
        w_be(&w, db_listen_port, 2);
        c->job = J_NONE;
        c->done = 1;
        return w.n;
    }
    switch (c->job) {
    case J_SMALL:
        if (c->rtype == 0xFFFF)          /* the hello, back */
            w_n4(&w, 1);
        else if (c->rtype == 0x0000) {
            w_head(&w, c->tx, 0x4000, "66");
            w_n4(&w, 0);
            w_n4(&w, db_device());
        } else if (c->id && c->rtype == 0x2002) {
            w_head(&w, c->tx, 0x4000, "66");
            w_n4(&w, c->rtype);
            w_n4(&w, 6);
        } else {                         /* not here */
            w_head(&w, c->tx, 0x4000, "66");
            w_n4(&w, c->rtype);
            w_n4(&w, 0xFFFFFFFFu);
        }
        c->job = J_NONE;
        return w.n;
    case J_MENU:
        if (!db_track(c->id, &t))
            t.title = t.artist = "", t.key[0] = 0, t.dur_s = t.bpm100 = 0;
        switch (c->part++) {
        case 0:
            w_head(&w, c->tx, 0x4001, "66");
            w_n4(&w, 0);
            w_n4(&w, 0);
            break;
        case 1: menu_item(&w, c->tx, 0x0004, t.title, c->id); break;
        case 2: menu_item(&w, c->tx, 0x0007, t.artist, 0); break;
        case 3: menu_item(&w, c->tx, 0x0002, "", 0); break;
        case 4: menu_item(&w, c->tx, 0x000B, "", t.dur_s); break;
        case 5: menu_item(&w, c->tx, 0x000D, "", t.bpm100); break;
        case 6: menu_item(&w, c->tx, 0x000F, t.key, 0); break;
        default:
            w_head(&w, c->tx, 0x4201, "");
            c->job = J_NONE;
            break;
        }
        return w.n;
    case J_BLOB:
        if (c->part == 0) {              /* the head, the blob's length (an empty blob: left out) */
            int kind = (int)c->count;
            uint32_t n = 0;
            if (db_track(c->id, &t))
                n = kind == B_ECUES || kind == B_OCUES ? t.ncues : 0;
            w_head(&w, c->tx, BLOB_TYPE[kind], kind == B_GRID ? "66636" : kind == B_ECUES ? "666366" :
                                               kind == B_OCUES ? "66636" : "6663");
            w_n4(&w, c->rtype);
            w_n4(&w, 0);
            w_n4(&w, c->blen);
            if (c->blen) {
                w.p[w.n++] = 0x14;
                w_be(&w, c->blen, 4);
            }
            c->part = (uint8_t)(kind + 1);   /* (the kind kept in part from here on, +1: never 0) */
            c->count = n;
            return w.n;
        }
        if (c->boff < c->blen) {
            uint32_t n = c->blen - c->boff;
            if (n > DB_CHUNK)
                n = DB_CHUNK;
            if (c->part - 1 >= B_DETAIL)
                n = body_ext(c, c->part - 1, c->boff, dst, n);
            else
                body(c, c->part - 1, c->boff, dst, n);
            c->boff += n;
            return n;
        }
        switch (c->part - 1) {           /* the arguments after the blob */
        case B_GRID: w_n4(&w, 0); break;
        case B_ECUES: w_n4(&w, c->count); w_n4(&w, 0); break;
        case B_OCUES: w_n4(&w, c->count); break;
        }
        c->job = J_NONE;
        return w.n;
    }
    return 0;
}

int db_in(db_conn_t *c, const uint8_t *b, uint32_t n)
{
    uint32_t used;
    if (n > sizeof c->in - c->in_n)
        return -1;                       /* (requests are short: one this long is not one) */
    memcpy(c->in + c->in_n, b, n);
    c->in_n += n;
    for (;;) {
        if (c->job != J_NONE || c->done)
            return 0;                    /* (one at a time: the next once this reply is out) */
        if (c->query) {
            uint32_t len;
            if (c->in_n < 4u)
                return 0;
            len = (uint32_t)c->in[0] << 24 | (uint32_t)c->in[1] << 16 | (uint32_t)c->in[2] << 8 | c->in[3];
            if (len < 1u || len > 64u)
                return -1;
            if (c->in_n < 4u + len)
                return 0;
            if (len < 14u || memcmp(c->in + 4, "RemoteDBServer", 14))
                return -1;
            c->job = J_SMALL;
            c->in_n = 0;
            return 0;
        }
        if (!c->greeted) {               /* the hello: a number 1, answered the same */
            static const uint8_t HELLO[5] = {0x11, 0, 0, 0, 1};
            if (c->in_n < 5u)
                return 0;
            if (memcmp(c->in, HELLO, 5))
                return -1;
            c->greeted = 1;
            used = 5;
            c->job = J_SMALL;
            c->rtype = 0xFFFF;           /* (the hello's echo: J_SMALL with this type) */
        } else {
            uint32_t tx = 0, type = 0, arg[12];
            int r;
            memset(arg, 0, sizeof arg);
            r = r_message(c->in, c->in_n, &tx, &type, arg);
            if (r < 0)
                return -1;
            if (r == 0)
                return 0;
            used = (uint32_t)r;
            start(c, tx, type, arg);
        }
        memmove(c->in, c->in + used, c->in_n - used);
        c->in_n -= used;
    }
}
