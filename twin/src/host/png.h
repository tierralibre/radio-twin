// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
#ifndef TWIN_PNG_H
#define TWIN_PNG_H

#include <stdbool.h>
#include <stdint.h>

// Writes 8-bit RGB as a PNG file with stored (uncompressed) data: no library needed, any viewer reads it.
bool png_write_rgb(const char *path, unsigned w, unsigned h, const uint8_t *rgb);

#endif
