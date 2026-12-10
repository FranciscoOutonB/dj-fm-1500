/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* fat.c against the files themselves: a drive image (FAT16 / FAT32 / exFAT, MBR / GPT / none) mounted, each file
 * found by its path (in another case too) and read whole and in odd pieces, compared with the file the image was
 * made from.   fat_test IMAGE SRCDIR PATH...   (exit 0 = all the same) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "fat.h"

static FILE *img;
static long base;
static unsigned reads;
static int rd(void *ctx, uint32_t lba, uint32_t count, uint8_t *buf)
{
    (void)ctx;
    reads++;
    if (fseek(img, base + (long)lba * 512L, SEEK_SET) || fread(buf, 512, count, img) != count)
        return -1;
    return 0;
}

int main(int argc, char **argv)
{
    fat_t fs;
    int i, fails = 0;
    static const char *T[] = {"?", "FAT16", "FAT32", "exFAT"};
    if (argc < 4)
        return 2;
    img = fopen(argv[1], "rb");
    if (!img || fat_mount(&fs, rd, 0)) {
        printf("FAIL %s: not mounted\n", argv[1]);
        return 1;
    }
    for (i = 3; i < argc; i++) {
        char src[512], alt[256];
        FILE *f;
        long n, k;
        uint8_t *want, *got;
        fat_file_t ff;
        size_t j;
        snprintf(src, sizeof src, "%s%s", argv[2], argv[i]);
        f = fopen(src, "rb");
        if (!f) { printf("FAIL no source %s\n", src); fails++; continue; }
        fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
        want = malloc((size_t)n + 1); got = malloc((size_t)n + 4096);
        fread(want, 1, (size_t)n, f); fclose(f);
        for (j = 0; argv[i][j] && j + 1 < sizeof alt; j++)          /* the path in other letters */
            alt[j] = (char)(j % 2 ? tolower((unsigned char)argv[i][j]) : toupper((unsigned char)argv[i][j]));
        alt[j] = 0;
        if (fat_open(&fs, alt, &ff)) { printf("FAIL %s: not found (as %s)\n", argv[i], alt); fails++; continue; }
        if ((long)ff.size != n) { printf("FAIL %s: size %u, not %ld\n", argv[i], (unsigned)ff.size, n); fails++; continue; }
        memset(got, 0xEE, (size_t)n + 4096);
        if (fat_read(&fs, &ff, 0, got, (uint32_t)n + 100u) != n || memcmp(got, want, (size_t)n)) {
            printf("FAIL %s: read whole\n", argv[i]); fails++; continue;
        }
        for (k = 0; k < n; ) {                                       /* odd pieces, from odd places */
            long len = 1 + (k * 7919 + 13) % 3001;
            int r = fat_read(&fs, &ff, (uint32_t)k, got, (uint32_t)len);
            long exp = k + len > n ? n - k : len;
            if (r != exp || memcmp(got, want + k, (size_t)exp)) {
                printf("FAIL %s: at %ld (%ld)\n", argv[i], k, len); fails++; break;
            }
            k += len;
        }
        free(want); free(got);
    }
    printf("%s %s %s (%s), %d files, %u sector reads\n", fails ? "FAIL" : "ok  ", argv[1], T[fs.type], fs.label,
           argc - 3, reads);
    return fails != 0;
}
