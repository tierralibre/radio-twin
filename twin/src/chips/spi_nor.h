// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// SPI NOR flash, 3-byte addresses: the 16 MB data flash and the 1 MB program flash. Commands as the public
// JEDEC-style parts define them.

#ifndef TWIN_SPI_NOR_H
#define TWIN_SPI_NOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	uint8_t *mem;
	bool borrowed;              // `mem` belongs to someone else (program flash: the array the CPU executes from)
	uint32_t size;
	uint8_t jedec[3];
	uint8_t uid[16];
	// A write or erase that starts below this address is counted in `protect_hits` (and refused when
	// `protect_enforce` is set). The radio keeps factory data there that no firmware may change.
	uint32_t protect_below;
	bool protect_enforce;

	bool selected, wel;
	uint8_t cmd;
	unsigned n;                 // bytes of the current command so far, the command byte included
	uint32_t addr;
	uint8_t page[256];          // page program data waiting for the end of the command
	unsigned page_len;
	uint32_t page_addr;

	uint64_t reads, programs, erases, bytes_programmed, protect_hits, unknown_cmds;
	uint32_t first_protect_addr;
	uint8_t last_unknown;
	bool dirty;
} spi_nor_t;

bool spi_nor_init(spi_nor_t *f, uint32_t size);
// The same part over memory the caller owns and keeps as it is.
void spi_nor_attach(spi_nor_t *f, uint8_t *mem, uint32_t size);
void spi_nor_free(spi_nor_t *f);
void spi_nor_select(spi_nor_t *f, bool selected);   // chip select; a command ends when it is released
uint8_t spi_nor_xfer(spi_nor_t *f, uint8_t out);

#endif
