/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* FAT16 / FAT32 / exFAT, read only (fat.h). From Microsoft's published FAT and exFAT specifications. */
#include <stdlib.h>
#include <string.h>
#include "fat.h"

#define SEC 512u

static uint32_t le16(const uint8_t *b) { return (uint32_t)(b[0] | b[1] << 8); }
static uint32_t le32(const uint8_t *b) { return le16(b) | le16(b + 2) << 16; }

static int sec_read(fat_t *fs, uint32_t lba)
{
    if (fs->sec_lba == lba)
        return 0;
    fs->sec_lba = 0xFFFFFFFFu;
    if (fs->read(fs->ctx, lba, 1, fs->sec))
        return -1;
    fs->sec_lba = lba;
    return 0;
}

/* a boot sector we read: its type, and the geometry filled */
static int vbr(fat_t *fs, const uint8_t *b, uint32_t lba)
{
    if (b[510] != 0x55 || b[511] != 0xAA)
        return FAT_NONE;
    if (!memcmp(b + 3, "EXFAT   ", 8)) {
        if (b[108] != 9u || b[109] > 15u)
            return FAT_NONE;                 /* 512-byte sectors only */
        fs->spc = 1u << b[109];
        fs->fat_lba = lba + le32(b + 80);
        fs->data_lba = lba + le32(b + 88);
        fs->nclus = le32(b + 92);
        fs->root_clus = le32(b + 96);
        return FAT_EX;
    }
    if ((b[0] == 0xEB || b[0] == 0xE9) && le16(b + 11) == SEC && b[13] && b[16]) {
        uint32_t spc = b[13], res = le16(b + 14), nf = b[16], rootn = le16(b + 17);
        uint32_t tot = le16(b + 19) ? le16(b + 19) : le32(b + 32);
        uint32_t fsz = le16(b + 22) ? le16(b + 22) : le32(b + 36);
        uint32_t rsecs = (rootn * 32u + SEC - 1u) / SEC, data, nclus;
        if (!res || !fsz || !tot)
            return FAT_NONE;
        data = res + nf * fsz + rsecs;
        if (data >= tot)
            return FAT_NONE;
        nclus = (tot - data) / spc;
        fs->spc = spc;
        fs->fat_lba = lba + res;
        fs->root_lba = lba + res + nf * fsz;
        fs->root_secs = rsecs;
        fs->data_lba = lba + data;
        fs->nclus = nclus;
        if (nclus < 4085u)
            return FAT_NONE;                 /* FAT12: floppies, not USB drives */
        if (nclus < 65525u)
            return FAT_16;
        fs->root_clus = le32(b + 44);
        return FAT_32;
    }
    return FAT_NONE;
}

int fat_mount(fat_t *fs, blk_read_fn read, void *ctx)
{
    uint32_t lba = 0, i;
    uint8_t *b;
    memset(fs, 0, sizeof *fs);
    fs->read = read;
    fs->ctx = ctx;
    fs->sec = (uint8_t *)malloc(SEC);
    fs->fsec = (uint8_t *)malloc(SEC);
    fs->sec_lba = fs->fsec_lba = 0xFFFFFFFFu;
    if (!fs->sec || !fs->fsec) {
        fat_unmount(fs);
        return -2;
    }
    b = fs->sec;
    if (sec_read(fs, 0))
        goto none;
    if ((fs->type = vbr(fs, b, 0)) != FAT_NONE)
        goto found;                          /* no partition table: a "superfloppy" */
    if (b[510] != 0x55 || b[511] != 0xAA)
        goto none;
    for (i = 0; i < 4u; i++) {
        const uint8_t *e = b + 446 + i * 16u;
        if (e[4] == 0xEE) {                  /* a protective MBR: the GPT's first partition */
            uint32_t ent, n, esz, k;
            if (sec_read(fs, 1) || memcmp(b, "EFI PART", 8))
                goto none;
            ent = le32(b + 72);
            n = le32(b + 80);
            esz = le32(b + 84);
            if (esz < 128u || esz > SEC)
                goto none;
            for (k = 0; k < n && k < 128u; k++) {
                uint32_t s = ent + k * esz / SEC, o = k * esz % SEC, z, nz = 0;
                if (sec_read(fs, s))
                    goto none;
                for (z = 0; z < 16u; z++)
                    nz |= b[o + z];
                if (nz) {
                    lba = le32(b + o + 32);
                    break;
                }
            }
            break;
        }
        if (e[4] && le32(e + 8)) {
            lba = le32(e + 8);
            break;
        }
    }
    if (!lba || sec_read(fs, lba) || (fs->type = vbr(fs, b, lba)) == FAT_NONE)
        goto none;
found:
    fs->part_lba = lba;
    if (fs->type == FAT_32 || fs->type == FAT_16)
        memcpy(fs->label, fs->type == FAT_32 ? b + 71 : b + 43, 11);
    for (i = 11; i > 0 && (fs->label[i - 1] == ' ' || !fs->label[i - 1]); i--)
        fs->label[i - 1] = 0;
    return 0;
none:
    fat_unmount(fs);
    return -1;
}

void fat_unmount(fat_t *fs)
{
    free(fs->sec);
    free(fs->fsec);
    fs->sec = fs->fsec = 0;
    fs->type = FAT_NONE;
}

/* the FAT's entry for cluster c: the next one; 0 at the chain's end or on a failure */
static uint32_t next_clus(fat_t *fs, uint32_t c)
{
    uint32_t w = fs->type == FAT_16 ? 2u : 4u, off = c * w, lba = fs->fat_lba + off / SEC, v;
    if (fs->fsec_lba != lba) {
        fs->fsec_lba = 0xFFFFFFFFu;
        if (fs->read(fs->ctx, lba, 1, fs->fsec))
            return 0;
        fs->fsec_lba = lba;
    }
    if (fs->type == FAT_16) {
        v = le16(fs->fsec + off % SEC);
        return v >= 2u && v < 0xFFF7u ? v : 0;
    }
    v = le32(fs->fsec + off % SEC);
    if (fs->type == FAT_32)
        v &= 0x0FFFFFFFu;
    return v >= 2u && v < (fs->type == FAT_32 ? 0x0FFFFFF7u : 0xFFFFFFF7u) && v < fs->nclus + 2u ? v : 0;
}

/* the cluster holding the file's idx-th cluster; 0 past its end */
static uint32_t clus_at(fat_t *fs, fat_file_t *f, uint32_t idx)
{
    uint32_t c, k;
    if (f->contig)
        return f->first + idx;
    if (f->c_clus && idx >= f->c_idx) {
        c = f->c_clus;
        k = f->c_idx;
    } else {
        c = f->first;
        k = 0;
    }
    while (k < idx && c) {
        c = next_clus(fs, c);
        k++;
    }
    if (c) {
        f->c_idx = k;
        f->c_clus = c;
    }
    return c;
}

int fat_read(fat_t *fs, fat_file_t *f, uint32_t off, uint8_t *buf, uint32_t n)
{
    uint32_t cb = fs->spc * SEC, done = 0;
    if (f->size != 0xFFFFFFFFu) {
        if (off >= f->size)
            return 0;
        if (n > f->size - off)
            n = f->size - off;
    }
    while (done < n) {
        uint32_t o = off + done, lba, in_sec = o % SEC, take;
        if (!f->first) {                     /* FAT16's root: sectors in a row */
            uint32_t s = o / SEC;
            if (s >= fs->root_secs)
                break;
            lba = fs->root_lba + s;
        } else {
            uint32_t c = clus_at(fs, f, o / cb);
            if (!c || c < 2u)
                break;
            lba = fs->data_lba + (c - 2u) * fs->spc + (o % cb) / SEC;
            if (!in_sec && n - done >= SEC) {    /* whole sectors to the end of this cluster: one read */
                uint32_t left = fs->spc - (o % cb) / SEC, k = (n - done) / SEC, ci = o / cb;
                while (left < k && left < 128u) {    /* the next clusters that follow on the disk: the same read */
                    uint32_t nx = clus_at(fs, f, ++ci);
                    if (nx != c + 1u)
                        break;
                    c = nx;
                    left += fs->spc;
                }
                if (k > left)
                    k = left;
                if (fs->read(fs->ctx, lba, k, buf + done))
                    return -1;
                done += k * SEC;
                continue;
            }
        }
        if (sec_read(fs, lba))
            return -1;
        take = SEC - in_sec;
        if (take > n - done)
            take = n - done;
        memcpy(buf + done, fs->sec + in_sec, take);
        done += take;
    }
    return (int)done;
}

static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

/* name (UTF-16 units, as a directory has it) equals the path's part (UTF-8, ASCII's case not minded) */
static int name_eq(const uint16_t *u, uint32_t n, const char *p, uint32_t pn)
{
    uint32_t i = 0, j = 0;
    while (j < pn) {
        uint32_t c = (unsigned char)p[j++], m = 0;
        if (c >= 0xF0u)
            c &= 0x07u, m = 3;
        else if (c >= 0xE0u)
            c &= 0x0Fu, m = 2;
        else if (c >= 0xC0u)
            c &= 0x1Fu, m = 1;
        for (; m && j < pn; m--)
            c = c << 6 | ((unsigned char)p[j++] & 0x3Fu);
        if (c >> 16) {                   /* past the BMP: a surrogate pair */
            uint32_t x = c - (1u << 16);
            if (i + 2u > n || u[i] != 0xD800u + (x >> 10) || u[i + 1] != 0xDC00u + (x & 0x3FFu))
                return 0;
            i += 2;
            continue;
        }
        if (i >= n || (c < 128u ? up((int)u[i]) != up((int)c) : u[i] != c))
            return 0;
        i++;
    }
    return i == n;
}

/* in directory d, the entry called p (pn chars): into f */
static int find(fat_t *fs, fat_file_t *d, const char *p, uint32_t pn, fat_file_t *f)
{
    uint8_t e[32];
    uint16_t lfn[256];
    uint32_t off, lfn_n = 0, k;
    int lfn_ok = 0;
    if (fs->type == FAT_EX) {
        for (off = 0;; off += 32u) {
            uint32_t sec, nlen, attr, first, flags, len, got = 0;
            if (fat_read(fs, d, off, e, 32) != 32 || !e[0])
                return -1;
            if (e[0] != 0x85u)
                continue;
            sec = e[1];
            attr = le16(e + 4);
            if (sec < 2u || fat_read(fs, d, off + 32u, e, 32) != 32 || e[0] != 0xC0u)
                continue;
            flags = e[1];
            nlen = e[3];
            first = le32(e + 20);
            len = le32(e + 24);              /* (the high word: drives past 4 GB files are not ours) */
            for (k = 2; k <= sec && got < nlen; k++) {
                uint32_t j;
                if (fat_read(fs, d, off + 32u * k, e, 32) != 32 || e[0] != 0xC1u)
                    break;
                for (j = 0; j < 15u && got < nlen; j++)
                    lfn[got++] = (uint16_t)le16(e + 2 + 2 * j);
            }
            off += 32u * sec;
            if (got == nlen && name_eq(lfn, nlen, p, pn)) {
                memset(f, 0, sizeof *f);
                f->first = first;
                f->size = len;
                f->contig = (uint8_t)((flags & 2u) != 0);
                f->dir = (uint8_t)((attr & 0x10u) != 0);
                return 0;
            }
        }
    }
    for (off = 0;; off += 32u) {
        if (fat_read(fs, d, off, e, 32) != 32 || !e[0])
            return -1;
        if (e[0] == 0xE5u) {
            lfn_ok = 0;
            continue;
        }
        if (e[11] == 0x0Fu) {                /* a long name's part: they come last part first */
            uint32_t ord = e[0] & 0x1Fu, base = (ord - 1u) * 13u, j;
            static const uint8_t AT[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
            if (!ord || ord > 20u)
                continue;
            if (e[0] & 0x40u) {
                lfn_ok = 1;
                lfn_n = 0;
            }
            for (j = 0; j < 13u; j++) {
                uint32_t c = le16(e + AT[j]);
                if (c == 0 || c == 0xFFFFu)
                    break;
                lfn[base + j] = (uint16_t)c;
                if (base + j + 1u > lfn_n)
                    lfn_n = base + j + 1u;
            }
            continue;
        }
        if (e[11] & 0x08u) {                 /* the volume label */
            lfn_ok = 0;
            continue;
        }
        {
            uint16_t sn[12];
            uint32_t m = 0, j, match;
            for (j = 0; j < 8u && e[j] != ' '; j++)
                sn[m++] = e[j];
            if (e[8] != ' ') {
                sn[m++] = '.';
                for (j = 8; j < 11u && e[j] != ' '; j++)
                    sn[m++] = e[j];
            }
            match = (lfn_ok && name_eq(lfn, lfn_n, p, pn)) || name_eq(sn, m, p, pn);
            lfn_ok = 0;
            if (match) {
                memset(f, 0, sizeof *f);
                f->first = le16(e + 26) | (fs->type == FAT_32 ? le16(e + 20) << 16 : 0u);
                f->dir = (uint8_t)((e[11] & 0x10u) != 0);
                f->size = f->dir ? 0xFFFFFFFFu : le32(e + 28);
                if (f->dir && !f->first && fs->type == FAT_32)
                    f->first = fs->root_clus;    /* ".." to the root */
                return 0;
            }
        }
    }
}

int fat_open(fat_t *fs, const char *path, fat_file_t *f)
{
    fat_file_t d;
    memset(&d, 0, sizeof d);
    d.dir = 1;
    d.size = 0xFFFFFFFFu;
    d.first = fs->type == FAT_16 ? 0 : fs->root_clus;
    if (fs->type == FAT_NONE)
        return -1;
    for (;;) {
        uint32_t n = 0;
        while (*path == '/')
            path++;
        if (!*path) {
            *f = d;
            return 0;
        }
        while (path[n] && path[n] != '/')
            n++;
        if (!d.dir || find(fs, &d, path, n, f))
            return -1;
        if (fs->type == FAT_EX && f->dir)
            ;                                /* (exFAT gives a directory's size: it reads to that) */
        path += n;
        d = *f;
    }
}
