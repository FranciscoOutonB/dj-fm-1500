/* SPDX-License-Identifier: MPL-2.0 */
/* The FM-1's toolchain has no C library headers: what the app uses of <string.h>, as fm1-base and felucca-bsp give
 * it (bsp/chip/libc.c, ble/shim/misc.c). The firmware only (fm1.toml device_include); the host has its own. */
#pragma once
#include <stddef.h>
void *memset(void *d, int c, unsigned n);   /* (felucca-bsp's: unsigned, not size_t) */
void *memcpy(void *d, const void *s, unsigned n);
void *memmove(void *d, const void *s, size_t n);
int memcmp(const void *a, const void *b, unsigned n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
char *strcpy(char *d, const char *s);
