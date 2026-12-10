/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* A small read-only reader for USB drives: FAT16, FAT32 and exFAT, on a drive with an MBR, a GPT or none (the first
 * partition with a filesystem). Paths found without regard to case (ASCII), by long names too. 512-byte sectors.
 * Two sectors in RAM (malloc at mount); whole sectors go straight to the caller's buffer, several in one read. */
#pragma once
#include <stdint.h>

typedef int (*blk_read_fn)(void *ctx, uint32_t lba, uint32_t count, uint8_t *buf);   /* 0 = read */

enum { FAT_NONE, FAT_16, FAT_32, FAT_EX };

typedef struct {
    blk_read_fn read;
    void *ctx;
    int type;
    uint32_t part_lba;
    uint32_t spc;                         /* sectors per cluster */
    uint32_t fat_lba, data_lba;           /* data_lba: cluster 2 */
    uint32_t root_clus;                   /* FAT32, exFAT */
    uint32_t root_lba, root_secs;         /* FAT16's fixed root */
    uint32_t nclus;
    uint8_t *sec;                         /* a data sector (malloc) */
    uint32_t sec_lba;
    uint8_t *fsec;                        /* a FAT sector */
    uint32_t fsec_lba;
    char label[12];
} fat_t;

typedef struct {
    uint32_t first;                       /* first cluster; 0: FAT16's root */
    uint32_t size;                        /* bytes; 0xFFFFFFFF a FAT directory (to its chain's end) */
    uint8_t contig;                       /* exFAT's NoFatChain */
    uint8_t dir;
    uint32_t c_idx, c_clus;               /* the last cluster reached: its index in the file, its number */
} fat_file_t;

int fat_mount(fat_t *fs, blk_read_fn read, void *ctx);   /* 0 = mounted; -1 no filesystem we read; -2 no memory */
void fat_unmount(fat_t *fs);
int fat_open(fat_t *fs, const char *path, fat_file_t *f);   /* "/PIONEER/rekordbox/export.pdb": 0 = found */
int fat_read(fat_t *fs, fat_file_t *f, uint32_t off, uint8_t *buf, uint32_t n);   /* bytes read, -1 failed */
