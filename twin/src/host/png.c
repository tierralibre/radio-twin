// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors

#include "png.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t crc_table[256];

static uint32_t crc32(uint32_t crc, const uint8_t *p, size_t n)
{
	if (!crc_table[1]) {
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++)
				c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			crc_table[i] = c;
		}
	}
	crc = ~crc;
	while (n--)
		crc = crc_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
	return ~crc;
}

static void be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static bool chunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
	uint8_t head[8], tail[4];

	be32(head, len);
	memcpy(head + 4, type, 4);
	uint32_t crc = crc32(0, head + 4, 4);
	if (len)
		crc = crc32(crc, data, len);
	be32(tail, crc);
	return fwrite(head, 1, 8, f) == 8 && (!len || fwrite(data, 1, len, f) == len) && fwrite(tail, 1, 4, f) == 4;
}

bool png_write_rgb(const char *path, unsigned w, unsigned h, const uint8_t *rgb)
{
	size_t row = 1 + 3 * (size_t)w, raw_len = row * h;
	// zlib stream: 2 header bytes, stored blocks of at most 65535 bytes (5 bytes each), 4 bytes of checksum
	size_t blocks = (raw_len + 65534) / 65535, z_len = 2 + raw_len + 5 * blocks + 4;
	uint8_t *z = malloc(z_len), *raw = malloc(raw_len);
	bool ok = false;

	if (z && raw) {
		uint32_t a = 1, b = 0;
		for (unsigned y = 0; y < h; y++) {
			raw[y * row] = 0;
			memcpy(raw + y * row + 1, rgb + 3 * (size_t)w * y, 3 * (size_t)w);
		}
		for (size_t i = 0; i < raw_len; i++) {
			a = (a + raw[i]) % 65521;
			b = (b + a) % 65521;
		}
		size_t o = 0;
		z[o++] = 0x78;
		z[o++] = 0x01;
		for (size_t pos = 0; pos < raw_len;) {
			size_t n = raw_len - pos > 65535 ? 65535 : raw_len - pos;
			z[o++] = pos + n == raw_len;
			z[o++] = (uint8_t)n;
			z[o++] = (uint8_t)(n >> 8);
			z[o++] = (uint8_t)~n;
			z[o++] = (uint8_t)(~n >> 8);
			memcpy(z + o, raw + pos, n);
			o += n;
			pos += n;
		}
		be32(z + o, b << 16 | a);
		o += 4;
		FILE *f = fopen(path, "wb");
		if (f) {
			uint8_t ihdr[13];
			be32(ihdr, w);
			be32(ihdr + 4, h);
			ihdr[8] = 8;
			ihdr[9] = 2;
			ihdr[10] = ihdr[11] = ihdr[12] = 0;
			ok = fwrite("\x89PNG\r\n\x1a\n", 1, 8, f) == 8 && chunk(f, "IHDR", ihdr, 13) &&
			     chunk(f, "IDAT", z, (uint32_t)o) && chunk(f, "IEND", NULL, 0);
			ok = fclose(f) == 0 && ok;
		}
	}
	free(z);
	free(raw);
	return ok;
}
