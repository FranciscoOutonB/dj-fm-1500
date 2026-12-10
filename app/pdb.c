/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* rekordbox's export.pdb a page at a time (pdb.h): Foton's RekordboxPDB.swift in C. */
#include <stdlib.h>
#include <string.h>

#ifndef PDB_MAX_TRACKS
#define PDB_MAX_TRACKS 1000000u            /* tracks indexed at most (the firmware: app.c sets fewer) */
#endif
#include "pdb.h"

enum { T_TRACKS = 0, T_GENRES = 1, T_ARTISTS = 2, T_ALBUMS = 3, T_KEYS = 5, T_PL_TREE = 7, T_PL_ENTRIES = 8 };

static uint32_t pdb_u16(const uint8_t *b, uint32_t n, uint32_t o) { return o + 2u <= n ? (uint32_t)(b[o] | b[o + 1] << 8) : 0; }
static uint32_t pdb_u32(const uint8_t *b, uint32_t n, uint32_t o) { return o + 4u <= n ? pdb_u16(b, n, o) | pdb_u16(b, n, o + 2) << 16 : 0; }

static void put_utf8(char *out, uint32_t size, uint32_t *k, uint32_t c)
{
    uint8_t t[4];
    uint32_t n, i;
    if (c < 0x80u) {
        t[0] = (uint8_t)c;
        n = 1;
    } else if (c < 0x800u) {
        t[0] = (uint8_t)(0xC0u | c >> 6);
        t[1] = (uint8_t)(0x80u | (c & 63u));
        n = 2;
    } else if (c < (1u << 16)) {
        t[0] = (uint8_t)(0xE0u | c >> 12);
        t[1] = (uint8_t)(0x80u | (c >> 6 & 63u));
        t[2] = (uint8_t)(0x80u | (c & 63u));
        n = 3;
    } else {
        t[0] = (uint8_t)(0xF0u | c >> 18);
        t[1] = (uint8_t)(0x80u | (c >> 12 & 63u));
        t[2] = (uint8_t)(0x80u | (c >> 6 & 63u));
        t[3] = (uint8_t)(0x80u | (c & 63u));
        n = 4;
    }
    if (*k + n + 1u > size)
        return;                          /* cut at a whole character */
    for (i = 0; i < n; i++)
        out[(*k)++] = (char)t[i];
}

void pdb_string(const uint8_t *b, uint32_t n, uint32_t o, char *out, uint32_t size)
{
    uint32_t k = 0, i, len, kind;
    out[0] = 0;
    if (o >= n || size == 0)
        return;
    kind = b[o];
    if (kind & 1u) {                     /* short ASCII: the length in the kind byte */
        len = (kind >> 1) - 1u;
        if ((int32_t)len <= 0 || o + 1u + len > n)
            return;
        for (i = 0; i < len && k + 1u < size; i++)
            out[k++] = (char)b[o + 1u + i];
    } else {
        len = pdb_u16(b, n, o + 1u);
        if (len <= 4u || o + len > n)
            return;
        len -= 4u;
        if (kind == 0x40u) {
            for (i = 0; i < len && k + 1u < size; i++)
                out[k++] = (char)b[o + 4u + i];
        } else if (kind == 0x90u) {
            for (i = 0; i + 1u < len; i += 2u) {
                uint32_t c = pdb_u16(b, n, o + 4u + i);
                if (c >= 0xD800u && c < 0xDC00u && i + 3u < len) {   /* a surrogate pair */
                    uint32_t c2 = pdb_u16(b, n, o + 6u + i);
                    if (c2 >= 0xDC00u && c2 < 0xE000u) {
                        c = (1u << 16) + ((c - 0xD800u) << 10) + (c2 - 0xDC00u);
                        i += 2u;
                    } else
                        c = 0xFFFDu;
                } else if (c >= 0xD800u && c < 0xE000u)
                    c = 0xFFFDu;
                put_utf8(out, size, &k, c);
            }
        }
    }
    out[k] = 0;
}

#define PDB_ROWS 256u                    /* rows a page can hold that we read (a 4 KB page of tracks has ~20) */
static uint16_t s_rows[PDB_ROWS];

static int load_page(pdb_t *db, uint32_t p)
{
    if (db->page_no == (int32_t)p)
        return 0;
    db->page_no = -1;
    if (p >= db->npages_file ||
        db->read(db->ctx, p * db->page_size, db->page, db->page_size) != (int)db->page_size)
        return -1;
    db->page_no = (int32_t)p;
    return 0;
}

/* the present rows of the page in RAM: their offsets, in the order Foton lists them; returns how many (max 0: count) */
static uint32_t page_rows(pdb_t *db, uint16_t *rows, uint32_t max)
{
    const uint8_t *b = db->page;
    uint32_t ps = db->page_size, small, large, count, g, k, n = 0;
    if (b[0x1B] & 0x40u)                 /* an index page */
        return 0;
    small = b[0x18];
    large = pdb_u16(b, ps, 0x22);
    count = large > small && large != 0x1FFFu ? large : small;
    for (g = 0; g < (count + 15u) / 16u; g++) {
        uint32_t base = ps - g * 0x24u, present;
        if (base < 0x28u + 6u + 32u)
            break;
        present = pdb_u16(b, ps, base - 4u);
        for (k = 0; k < 16u; k++)
            if (present >> k & 1u) {
                if (n < max)
                    rows[n] = (uint16_t)(0x28u + pdb_u16(b, ps, base - 6u - 2u * k));
                n++;
            }
    }
    return n;
}

/* walks a table: fn(db, row offset, arg) for each row; stops when fn returns nonzero (that value) */
typedef int (*row_fn)(pdb_t *db, uint32_t row, void *arg);
static int walk(pdb_t *db, int table, row_fn fn, void *arg)
{
    uint16_t *rows = s_rows;
    uint32_t page = db->first[table], guard = 0, i, n;
    int r;
    if (!db->first[table] && !db->last[table])
        return 0;
    for (;;) {
        if (load_page(db, page))
            return 0;                    /* past the file's end: the rows so far (as Foton) */
        n = page_rows(db, rows, PDB_ROWS);
        for (i = 0; i < n && i < PDB_ROWS; i++)
            if ((r = fn(db, rows[i], arg)) != 0)
                return r;
        if (page == db->last[table] || ++guard > db->npages_file)
            break;
        page = pdb_u32(db->page, db->page_size, 12);
    }
    return 0;
}

static void track_row(pdb_t *db, uint32_t r, pdb_track_t *t)
{
    const uint8_t *b = db->page;
    uint32_t n = db->page_size;
    memset(t, 0, sizeof *t);
    t->id = pdb_u32(b, n, r + 72u);
    t->key_id = pdb_u32(b, n, r + 32u);
    t->artist_id = pdb_u32(b, n, r + 68u);
    t->bpm100 = pdb_u32(b, n, r + 56u);
    t->dur_s = pdb_u16(b, n, r + 84u);
    pdb_string(b, n, r + pdb_u16(b, n, r + 94u + 17u * 2u), t->title, sizeof t->title);
    pdb_string(b, n, r + pdb_u16(b, n, r + 94u + 14u * 2u), t->anlz, sizeof t->anlz);
    pdb_string(b, n, r + pdb_u16(b, n, r + 94u + 20u * 2u), t->file, sizeof t->file);
}

typedef struct {
    uint32_t id;
    char *out;
    uint32_t size;
    int table;
} name_q_t;
static int name_row(pdb_t *db, uint32_t r, void *arg)
{
    name_q_t *q = (name_q_t *)arg;
    const uint8_t *b = db->page;
    uint32_t n = db->page_size;
    if (q->table == T_ARTISTS) {
        uint32_t sub = pdb_u16(b, n, r), ofs;
        if (pdb_u32(b, n, r + 4u) != q->id)
            return 0;
        ofs = sub == 0x64u ? pdb_u16(b, n, r + 10u) : (r + 9u < n ? b[r + 9u] : 0u);
        pdb_string(b, n, r + ofs, q->out, q->size);
    } else {
        if (pdb_u32(b, n, r) != q->id)
            return 0;
        pdb_string(b, n, r + 8u, q->out, q->size);
    }
    return 1;
}

static void names(pdb_t *db, pdb_track_t *t)
{
    name_q_t q;
    q.id = t->artist_id;
    q.out = t->artist;
    q.size = sizeof t->artist;
    q.table = T_ARTISTS;
    if (q.id)
        walk(db, T_ARTISTS, name_row, &q);
    q.id = t->key_id;
    q.out = t->key;
    q.size = sizeof t->key;
    q.table = T_KEYS;
    if (q.id)
        walk(db, T_KEYS, name_row, &q);
}

void pdb_iter_begin(pdb_t *db, pdb_iter_t *it)
{
    memset(it, 0, sizeof *it);
    it->page = db->first[T_TRACKS];
    it->last = db->last[T_TRACKS];
    it->done = !db->first[T_TRACKS] && !db->last[T_TRACKS];
    it->row = 0xFFFFFFFFu;               /* the page is not read yet */
}

int pdb_iter_next(pdb_t *db, pdb_iter_t *it, pdb_track_t *t)
{
    uint16_t *rows = s_rows;
    for (;;) {
        uint32_t n;
        if (it->done)
            return 0;
        if (load_page(db, it->page)) {
            it->done = 1;                /* past the file's end: the rows so far (as Foton) */
            return 0;
        }
        n = page_rows(db, rows, PDB_ROWS);
        if (it->row == 0xFFFFFFFFu)
            it->row = 0;
        if (it->row < n && it->row < PDB_ROWS) {
            track_row(db, rows[it->row++], t);
            return 1;
        }
        if (it->page == it->last || ++it->visited > db->npages_file) {
            it->done = 1;
            return 0;
        }
        it->page = pdb_u32(db->page, db->page_size, 12);
        it->row = 0xFFFFFFFFu;
    }
}

static int pl_row(pdb_t *db, uint32_t r, void *arg)
{
    const uint8_t *b = db->page;
    uint32_t n = db->page_size;
    pdb_playlist_t *p;
    (void)arg;
    if (db->npl >= PDB_NPL)
        return 1;
    p = &db->pl[db->npl++];
    p->parent = pdb_u32(b, n, r);
    p->sort = pdb_u32(b, n, r + 8u);
    p->id = pdb_u32(b, n, r + 12u);
    p->folder = pdb_u32(b, n, r + 16u) != 0;
    pdb_string(b, n, r + 20u, p->name, sizeof p->name);
    return 0;
}

int pdb_open(pdb_t *db, pdb_read_fn read, void *ctx)
{
    uint8_t h[28 + 16 * 16];
    uint32_t i, tables, cap = 256, size_guess;
    pdb_iter_t it;
    pdb_track_t t;
    memset(db, 0, sizeof *db);
    db->read = read;
    db->ctx = ctx;
    db->page_no = -1;
    if (read(ctx, 0, h, 28) != 28)
        return -1;
    db->page_size = pdb_u32(h, 28, 4);
    tables = pdb_u32(h, 28, 8);
    db->npages_file = tables;            /* (for the screen, if the header is refused) */
    if (db->page_size < 512u || db->page_size > 16384u || !tables || tables >= 64u)
        return -3;
    if (tables > 16u)
        tables = 16u;
    if (read(ctx, 28, h + 28, tables * 16u) != (int)(tables * 16u))
        return -1;
    for (i = 0; i < tables; i++) {
        uint32_t o = 28u + i * 16u, type = pdb_u32(h, sizeof h, o);
        if (type < 16u) {
            db->first[type] = pdb_u32(h, sizeof h, o + 8u);
            db->last[type] = pdb_u32(h, sizeof h, o + 12u);
        }
    }
    size_guess = pdb_u32(h, 28, 12);         /* next_unused_page: the pages the file has */
    db->npages_file = size_guess ? size_guess : (1u << 16);
    db->page = (uint8_t *)malloc(db->page_size);
    db->loc = (pdb_loc_t *)malloc(cap * sizeof *db->loc);
    db->pl = (pdb_playlist_t *)malloc(PDB_NPL * sizeof *db->pl);
    if (!db->page || !db->loc || !db->pl) {
        pdb_close(db);
        return -2;
    }
    pdb_iter_begin(db, &it);
    for (;;) {
        uint32_t page, row;
        int r = pdb_iter_next(db, &it, &t);
        if (r < 0) {
            pdb_close(db);
            return -1;
        }
        if (!r)
            break;
        page = (uint32_t)db->page_no;   /* (the page this row came from) */
        page_rows(db, s_rows, PDB_ROWS);
        row = s_rows[it.row - 1u];
        if (db->ntracks >= PDB_MAX_TRACKS)
            break;                       /* (the rest left out: the heap is WiFi's too) */
        if (db->ntracks == cap) {
            pdb_loc_t *l = (pdb_loc_t *)malloc(cap * 2u * sizeof *l);
            if (l) {
                memcpy(l, db->loc, cap * sizeof *l);   /* (no realloc in the firmware's heap) */
                free(db->loc);
            }
            if (!l)
                break;                   /* as many as fit */
            db->loc = l;
            cap *= 2u;
        }
        db->loc[db->ntracks].id = t.id;
        db->loc[db->ntracks].page = (uint16_t)page;
        db->loc[db->ntracks].row = (uint16_t)row;
        db->ntracks++;
    }
    walk(db, T_PL_TREE, pl_row, 0);
    for (i = 1; i < db->npl; i++) {      /* by parent, then order (Foton's sort) */
        uint32_t j;
        for (j = i; j > 0; j--) {
            pdb_playlist_t *a = &db->pl[j - 1], *b = &db->pl[j], x;
            if (a->parent < b->parent || (a->parent == b->parent && a->sort <= b->sort))
                break;
            x = *a;
            *a = *b;
            *b = x;
        }
    }
    return 0;
}

void pdb_close(pdb_t *db)
{
    free(db->page);
    free(db->loc);
    free(db->pl);
    db->page = 0;
    db->loc = 0;
    db->pl = 0;
    db->ntracks = db->npl = 0;
}

int pdb_track_at(pdb_t *db, uint32_t i, pdb_track_t *t, int want)
{
    if (i >= db->ntracks || load_page(db, db->loc[i].page))
        return 0;
    track_row(db, db->loc[i].row, t);
    if (want == PDB_WANT_ALL)
        names(db, t);
    return 1;
}

/* sorting a list (the browser's): each position's key, from one pass over the tracks (and one over the artists) */
typedef struct {
    const uint32_t *ids;
    uint32_t n, *key;
} sortq_t;
static int artist_key_row(pdb_t *db, uint32_t r, void *arg)
{
    sortq_t *q = (sortq_t *)arg;
    const uint8_t *b = db->page;
    uint32_t n = db->page_size, sub = pdb_u16(b, n, r), ofs, id = pdb_u32(b, n, r + 4u), k = 0, j;
    char name[24];
    ofs = sub == 0x64u ? pdb_u16(b, n, r + 10u) : (r + 9u < n ? b[r + 9u] : 0u);
    pdb_string(b, n, r + ofs, name, sizeof name);
    for (j = 0; j < 4u; j++) {           /* the name's first four letters, case not minded (past ASCII: after Z) */
        uint32_t c = (uint8_t)name[j];
        if (c >= 'a' && c <= 'z')
            c -= 32u;
        else if (c >= 0x80u)
            c = 0x7Eu;
        k = k << 8 | c;
        if (!name[j]) {
            k <<= 8u * (3u - j);
            break;
        }
    }
    for (j = 0; j < q->n; j++)
        if (q->key[j] == (0x80000000u | id))
            q->key[j] = k;
    return 0;
}

int pdb_sort_keys(pdb_t *db, const uint32_t *ids, uint32_t n, int by, uint32_t *key)
{
    uint32_t i, j;
    sortq_t q;
    for (j = 0; j < n; j++)
        key[j] = 0xFFFFFFFFu;
    for (i = 0; i < db->ntracks; i++) {
        const uint8_t *b;
        uint32_t ps = db->page_size, r = db->loc[i].row, k;
        if (load_page(db, db->loc[i].page))
            return -1;
        b = db->page;
        k = by == PDB_BY_BPM ? pdb_u32(b, ps, r + 56u) : 0x80000000u | pdb_u32(b, ps, r + 68u);
        if (!ids) {
            if (i < n)
                key[i] = k;
        } else
            for (j = 0; j < n; j++)
                if (ids[j] == db->loc[i].id)
                    key[j] = k;
    }
    if (by == PDB_BY_ARTIST) {
        q.ids = ids;
        q.n = n;
        q.key = key;
        walk(db, T_ARTISTS, artist_key_row, &q);
        for (j = 0; j < n; j++)
            if (key[j] & 0x80000000u)
                key[j] = 0x7F7F7F7Fu;    /* no artist: last */
    }
    return 0;
}

int pdb_track_by_id(pdb_t *db, uint32_t id, pdb_track_t *t, int want)
{
    uint32_t i;
    for (i = 0; i < db->ntracks; i++)
        if (db->loc[i].id == id)
            return pdb_track_at(db, i, t, want);
    return 0;
}

typedef struct {
    uint32_t pl, *ids, *idx, max, n;
} entries_q_t;
static int entry_row(pdb_t *db, uint32_t r, void *arg)
{
    entries_q_t *q = (entries_q_t *)arg;
    const uint8_t *b = db->page;
    uint32_t n = db->page_size, k;
    if (pdb_u32(b, n, r + 8u) != q->pl || q->n >= q->max)
        return 0;
    k = q->n++;                          /* sorted by the entry's index as they come */
    while (k > 0 && q->idx[k - 1] > pdb_u32(b, n, r)) {
        q->idx[k] = q->idx[k - 1];
        q->ids[k] = q->ids[k - 1];
        k--;
    }
    q->idx[k] = pdb_u32(b, n, r);
    q->ids[k] = pdb_u32(b, n, r + 4u);
    return 0;
}

int pdb_playlist_tracks(pdb_t *db, uint32_t playlist_id, uint32_t *ids, uint32_t max)
{
    entries_q_t q;
    q.pl = playlist_id;
    q.ids = ids;
    q.max = max;
    q.n = 0;
    q.idx = (uint32_t *)malloc((max ? max : 1u) * sizeof *q.idx);
    if (!q.idx)
        return 0;
    walk(db, T_PL_ENTRIES, entry_row, &q);
    free(q.idx);
    return (int)q.n;
}
