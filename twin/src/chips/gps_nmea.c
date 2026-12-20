// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors

#include "gps_nmea.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

void gps_nmea_init(gps_nmea_t *g)
{
	memset(g, 0, sizeof *g);
	g->utc_start = 851774400u;   // 2026-12-29 12:00:00 UTC: any fixed moment keeps runs repeatable
}

static size_t sentence(char *out, size_t cap, const char *body)
{
	unsigned sum = 0;

	for (const char *p = body; *p; p++)
		sum ^= (unsigned char)*p;
	int n = snprintf(out, cap, "$%s*%02X\r\n", body, sum);
	return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

// Civil date from days since 2000-01-01 (a Saturday); valid for this century.
static void date_of(uint32_t days, unsigned *d, unsigned *m, unsigned *y)
{
	static const uint8_t len[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	unsigned year = 2000;

	for (;;) {
		unsigned n = (year % 4 == 0) ? 366 : 365;
		if (days < n)
			break;
		days -= n;
		year++;
	}
	unsigned month = 0;
	for (;;) {
		unsigned n = len[month] + (month == 1 && year % 4 == 0);
		if (days < n)
			break;
		days -= n;
		month++;
	}
	*d = days + 1;
	*m = month + 1;
	*y = year % 100;
}

static void degrees(double v, int width, char *out, size_t cap)
{
	double a = fabs(v);
	unsigned deg = (unsigned)a;
	snprintf(out, cap, "%0*u%07.4f", width, deg, (a - deg) * 60.0);
}

size_t gps_nmea_poll(gps_nmea_t *g, bool powered, uint64_t now, uint64_t cps, char *out, size_t cap)
{
	if (!g->fitted)
		return 0;
	if (powered && !g->powered)
		g->next_cycle = now + cps;   // the first sentence about a second after power-on
	g->powered = powered;
	if (!powered || now < g->next_cycle)
		return 0;
	g->next_cycle += cps;

	uint32_t t = g->utc_start + (uint32_t)(now / cps);
	unsigned d, m, y, sod = t % 86400u;
	char body[120], lat[16], lon[16];
	size_t n = 0;

	date_of(t / 86400u, &d, &m, &y);
	if (g->has_fix) {
		degrees(g->lat, 2, lat, sizeof lat);
		degrees(g->lon, 3, lon, sizeof lon);
		snprintf(body, sizeof body, "GNRMC,%02u%02u%02u.000,A,%s,%c,%s,%c,0.00,0.00,%02u%02u%02u,,,A", sod / 3600,
		         sod / 60 % 60, sod % 60, lat, g->lat < 0 ? 'S' : 'N', lon, g->lon < 0 ? 'W' : 'E', d, m, y);
		n += sentence(out + n, cap - n, body);
		snprintf(body, sizeof body, "GNGGA,%02u%02u%02u.000,%s,%c,%s,%c,1,08,1.0,%.1f,M,0.0,M,,", sod / 3600,
		         sod / 60 % 60, sod % 60, lat, g->lat < 0 ? 'S' : 'N', lon, g->lon < 0 ? 'W' : 'E', g->alt_m);
		n += sentence(out + n, cap - n, body);
	} else {
		snprintf(body, sizeof body, "GNRMC,%02u%02u%02u.000,V,,,,,,,%02u%02u%02u,,,N", sod / 3600, sod / 60 % 60,
		         sod % 60, d, m, y);
		n += sentence(out + n, cap - n, body);
		snprintf(body, sizeof body, "GNGGA,%02u%02u%02u.000,,,,,0,00,25.5,,,,,,", sod / 3600, sod / 60 % 60,
		         sod % 60);
		n += sentence(out + n, cap - n, body);
	}
	g->sentences += 2;
	return n;
}
