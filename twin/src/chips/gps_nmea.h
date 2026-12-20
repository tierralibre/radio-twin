// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// A GPS module that speaks NMEA 0183 at 9600 baud, as the ATGM336H on the board does: from about one second after
// power-on it sends RMC and GGA once a second, with or without a fix (hardware-dm32.md section 12).

#ifndef TWIN_GPS_NMEA_H
#define TWIN_GPS_NMEA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	bool fitted;              // false: no module answers (the line stays quiet)
	bool has_fix;
	double lat, lon, alt_m;   // degrees north and east, meters
	uint32_t utc_start;       // seconds since 2000-01-01 00:00:00 UTC at the twin's time 0

	bool powered;
	uint64_t next_cycle;
	uint64_t sentences;
} gps_nmea_t;

void gps_nmea_init(gps_nmea_t *g);
// Call often. Returns the number of bytes of sentences written to `out` that the module sends now (0 mostly).
size_t gps_nmea_poll(gps_nmea_t *g, bool powered, uint64_t now, uint64_t cycles_per_second, char *out, size_t cap);

#endif
