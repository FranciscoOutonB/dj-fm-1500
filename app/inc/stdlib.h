/* SPDX-License-Identifier: MPL-2.0 */
/* <stdlib.h> for the firmware: the heap of fm1-base's shim (ble/shim/misc.c), shared with WiFi (lwIP). No realloc. */
#pragma once
#include <stddef.h>
void *malloc(size_t n);
void *calloc(size_t a, size_t b);
void free(void *p);
