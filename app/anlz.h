/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* rekordbox's analysis file (ANLZ0000.DAT): tagged sections after a "PMAI" header, big-endian; Foton's
 * Sources/FotonCore/RekordboxANLZ.swift in C, for what a deck needs: the beat grid (PQTZ), the memory points (PCOB) and
 * the preview waveform (PWAV).
 * Read in pieces from the drive (512 bytes in RAM). */
#pragma once
#include <stdint.h>
#include "deck.h"

typedef int (*anlz_read_fn)(void *ctx, uint32_t off, uint8_t *buf, uint32_t n);   /* bytes read, < 0 failed */

/* t->grid (malloc) and t->cues / t->ncues filled; the rest of t left as it is. size: the file's, or 0xFFFFFFFF.
 * 0 = a grid or cues found (or none in a valid file); -1 not an analysis file, or no memory for the grid */
int anlz_load(anlz_read_fn read, void *ctx, uint32_t size, track_t *t);

/* the preview waveform (PWAV, ANLZ.preview): ANLZ_WAVE columns, each a height 0..31 (the low 5 bits; whiteness, the
 * high 3, dropped as Foton does). The number of columns put in out (<= ANLZ_WAVE); 0 none */
#define ANLZ_WAVE 400u
uint32_t anlz_preview(anlz_read_fn read, void *ctx, uint32_t size, uint8_t *out);

/* where n tagged sections are in an analysis file (the .EXT's PWV3, PWV5, PSSI...): tags, n fourccs one after the
 * other ("PWV3PWV5"); for each, the section's offset in the file, its length and its header's length (0 0 0: none) */
void anlz_sections(anlz_read_fn read, void *ctx, uint32_t size, const char *tags, int n, uint32_t *off, uint32_t *len,
                   uint32_t *hl);
