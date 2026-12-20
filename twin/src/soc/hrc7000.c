// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// HR_C7000 system-on-chip model. See hrc7000.h for the sources. "Assumed" marks behavior no document states.

#include "hrc7000.h"
#include "sine_q.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TIMER_BASE 0x14000000u
#define WDT_BASE   0x14010000u
#define GPIOA_BASE 0x14020000u
#define UART0_BASE 0x14030000u
#define UART1_BASE 0x14040000u
#define I2C2_BASE  0x14080000u   // inside the chip: the real-time clock
#define SSI_BASE   0x140A0000u
#define SPI3_BASE  0x14150000u   // inside the chip: the eFuse
#define PSSI_BASE  0x04000000u   // the program flash controller's SPI port
#define PWM_BASE   0x140C0000u
#define ADC_BASE   0x140D0000u
#define DAC_BASE   0x140F0000u
#define GPIOB_BASE 0x14100000u
#define GPIOC_BASE 0x14110000u
#define LCDC_BASE  0x12000000u
#define PIC_BASE   0x17000000u
#define CACHE_BASE 0xE000F000u

#define SRC_TIMER1 1            // timer n is source n
#define SRC_UART1  10
#define SRC_UART0  12
#define SRC_PCM_RD 27           // the modem has played the speaker PCM block
#define SRC_PCM_WR 28           // the modem has filled the microphone PCM block
#define SRC_GPIOB  14

#define WDT_KEY    0x5ADA7200u
#define WDT_KNOCK  0x55AADD22u
#define WDT_CYCLES_PER_TICK (HRC_CPU_HZ / HRC_OSC_HZ)

// System registers this model acts on (offsets in the block at 0x11000000). The rest are plain storage.
#define SYS_SOFT_RSTN 0x000u
#define CLK_MGR_CTRL  0x004u
#define CLK_MGR_PLL   0x010u
#define CLK_MGR_DIV   0x024u
#define LCSFC_BAUDR   0x030u
#define QUAD_ENABLE   0x05Cu
#define CTRL_PLL_GO   (1u << 1)
#define CTRL_SOC_OSC  (1u << 3)
#define RSTN_RUN      0x180u      // CPU and system out of reset

static void resched(hrc7000_t *s);
static void audio_advance(hrc7000_t *s);
static void audio_control_written(hrc7000_t *s, uint32_t old, uint32_t now);
static void audio_irq_clear(hrc7000_t *s, uint32_t bits);

// The modem's audio registers, in the same block (modem-hrc7000.md 2.4, 8.1)
#define AUDIO_CONTROL 0x080u
#define LINEOUT_CTRL  0x088u      // bit 0: the codec's line out 2, the one the speaker hangs on
#define INTERP_CLEAR  0x3B0u
#define AUD_RING_FULL (1u << 31)  // read only: no room in the prompt FIFO for another push
#define AUD_RING_PLAY (1u << 7)
#define AUD_PCM_SPK   (1u << 5)
#define AUD_PCM_MIC   (1u << 4)

static uint32_t sys_get(const hrc7000_t *s, uint32_t off)
{
	const uint8_t *p = s->sys + off;
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void sys_set(hrc7000_t *s, uint32_t off, uint32_t v)
{
	for (unsigned i = 0; i < 4; i++)
		s->sys[off + i] = (uint8_t)(v >> (8 * i));
}

// ---- Clocks ---------------------------------------------------------------------------------------------------
// hardware-dm32.md 1.1 and what RadioFoundry's clock.c does. CLK_MGR_CTRL: bit 1 starts the PLL, bit 3 puts the
// chip on the 24 MHz oscillator (set after a reset), bit 31 is the PLL's lock flag, bit 30 says a clock switch
// is done. CLK_MGR_PLL: reference divider from bit 18, feedback divider from bit 6, post dividers in bits 5:3 and
// 2:0. CLK_MGR_DIV: bit 0 CPU to AHB, bits 3:1 AHB to APB (1: half).
// Assumed: the lock flag rises 100 us after bit 1 (the wait the user guide asks for before reading it); a clock
// switch is done at once; a divider field n divides by n + 1.
// Virtual time is counted in cycles of 168 MHz. A CPU clock that is not a whole fraction of that is beyond the
// model: counted in clock_unsupported and run at 168 MHz.
// A PLL register that holds no setting (a divider of 0) while the chip runs from the PLL: the vendor's firmware
// clears the register and writes its setting again in the next instruction, on every radio. Assumed: the PLL runs
// on as it was until a setting is there. Counted in clock_pll_rewrites; clock_pll_blank says it is so now.

static inline uint64_t apb_now(const hrc7000_t *s)
{
	return s->apb_base_tick + (s->cpu.cycles - s->apb_base_cycle) / s->apb_div;
}

static inline uint64_t apb_to_cycle(const hrc7000_t *s, uint64_t tick)
{
	return s->apb_base_cycle + (tick - s->apb_base_tick) * s->apb_div;
}

static uint32_t apb_hz(const hrc7000_t *s) { return HRC_CPU_HZ / s->apb_div; }

static void xip_update(hrc7000_t *s);

static void clock_update(hrc7000_t *s)
{
	uint32_t ctrl = sys_get(s, CLK_MGR_CTRL), pll = sys_get(s, CLK_MGR_PLL), div = sys_get(s, CLK_MGR_DIV);
	uint32_t cpu_div = HRC_CPU_HZ / HRC_OSC_HZ;
	bool blank = false;

	if (!(ctrl & CTRL_SOC_OSC)) {
		uint64_t num = (uint64_t)HRC_OSC_HZ * ((pll >> 6) & 0xFFF);
		uint64_t den = (uint64_t)((pll >> 18) & 0x3F) * ((pll >> 3) & 7) * (pll & 7);
		cpu_div = 1;
		if (!num || !den) {
			cpu_div = s->pll_div ? s->pll_div : 1;
			s->clock_pll_rewrites += !s->clock_pll_blank;
			s->clock_pll_blank = true;
			blank = true;
		} else if (num % den == 0 && HRC_CPU_HZ % (num / den) == 0) {
			cpu_div = (uint32_t)(HRC_CPU_HZ / (num / den));
			s->pll_div = cpu_div;
		} else {
			s->clock_unsupported++;
		}
	}
	if (!blank)
		s->clock_pll_blank = false;
	uint32_t apb_div = cpu_div * ((div & 1) + 1) * (((div >> 1) & 7) + 1);
	if (cpu_div != s->cpu_div || apb_div != s->apb_div) {
		s->apb_base_tick = apb_now(s);
		s->apb_base_cycle = s->cpu.cycles;
		s->clock_changes++;
		s->cpu_div = cpu_div;
		s->apb_div = apb_div;
	}
	s->cpu.cycles_per_insn = s->insn_cycles * cpu_div;
	xip_update(s);
}

// ---- Interrupt controller -----------------------------------------------------------------------------------
// A source interrupts when its line rises. A rise while the source is masked is kept and delivered at the unmask.
// A line that stays high does not interrupt again.

static void pic_update(hrc7000_t *s)
{
	s->cpu.irq_line = (s->pic_pending & ~s->pic_mask) != 0;
}

static void pic_set_line(hrc7000_t *s, unsigned src, bool level)
{
	uint64_t bit = 1ull << src;

	if (level && !(s->pic_line & bit))
		s->pic_pending |= bit;
	if (level)
		s->pic_line |= bit;
	else
		s->pic_line &= ~bit;
	pic_update(s);
}

// The CPU takes an interrupt. Assumed: the lowest-numbered waiting source goes first.
static unsigned pic_ack(void *ctx)
{
	hrc7000_t *s = ctx;
	uint64_t ready = s->pic_pending & ~s->pic_mask;

	if (!ready)
		return 0;
	unsigned src = 0;
	while (!((ready >> src) & 1))
		src++;
	s->pic_pending &= ~(1ull << src);
	s->irqs_taken[src]++;
	pic_update(s);
	return src + 32;
}

// ---- Timers ---------------------------------------------------------------------------------------------------
// Down-counters on the APB clock. Assumed (the register layout is that of a common timer block): enabling loads
// LOAD; the counter runs LOAD, LOAD-1 .. 0 and one tick later starts again, from LOAD in periodic mode and from
// 0xFFFFFFFF otherwise; the interrupt status is set when it reaches 0.

static void timer_advance(hrc7000_t *s, unsigned n)
{
	hrc_timer_t *t = &s->timer[n];
	uint64_t now = apb_now(s);

	if (!(t->ctrl & 1))
		return;
	for (;;) {
		uint64_t gone = now - t->start_apb;
		if (gone >= t->start_val && !t->zero_done) {
			t->zero_done = true;
			t->irq = true;
		}
		if (gone <= t->start_val)
			break;
		t->start_apb += (uint64_t)t->start_val + 1;
		t->start_val = (t->ctrl & 2) ? t->load : 0xFFFFFFFFu;
		t->zero_done = false;
	}
}

static void timer_lines(hrc7000_t *s)
{
	for (unsigned n = 0; n < HRC_NTIMERS; n++) {
		hrc_timer_t *t = &s->timer[n];
		pic_set_line(s, SRC_TIMER1 + n, (t->ctrl & 1) && t->irq && !(t->ctrl & 4));
	}
}

// The cycle at which timer n next reaches zero, or UINT64_MAX when nobody would notice.
static uint64_t timer_next(const hrc7000_t *s, unsigned n)
{
	const hrc_timer_t *t = &s->timer[n];

	if (!(t->ctrl & 1) || (t->ctrl & 4))
		return UINT64_MAX;
	uint64_t zero = t->start_apb + t->start_val;
	if (t->zero_done)
		zero += 1 + (uint64_t)((t->ctrl & 2) ? t->load : 0xFFFFFFFFu);
	return apb_to_cycle(s, zero);
}

static uint32_t timer_read(hrc7000_t *s, uint32_t off)
{
	unsigned n = off / 0x14;
	hrc_timer_t *t = &s->timer[n];

	timer_advance(s, n);
	switch (off % 0x14) {
	case 0x00: return t->load;
	case 0x04: return (t->ctrl & 1) ? t->start_val - (uint32_t)(apb_now(s) - t->start_apb) : t->load;
	case 0x08: return t->ctrl;
	case 0x0C:   // EOI: reading clears the interrupt
		t->irq = false;
		timer_lines(s);
		resched(s);
		return 0;
	case 0x10: return t->irq && !(t->ctrl & 4);
	}
	return 0;
}

static void timer_write(hrc7000_t *s, uint32_t off, uint32_t v)
{
	unsigned n = off / 0x14;
	hrc_timer_t *t = &s->timer[n];

	timer_advance(s, n);
	switch (off % 0x14) {
	case 0x00:
		t->load = v;
		break;
	case 0x08:
		if ((v & 1) && !(t->ctrl & 1)) {
			t->start_apb = apb_now(s);
			t->start_val = t->load;
			t->zero_done = false;
		}
		if (!(v & 1))
			t->irq = false;
		t->ctrl = v & 7;
		break;
	}
	timer_lines(s);
	resched(s);
}

// ---- Watchdog -------------------------------------------------------------------------------------------------

// hardware-dm32.md 3.5: a 35-bit counter at 24 MHz counts up from the load it took at the last feed; when it
// overflows, a second counter runs from RST_LOAD to 0x03FFFFFF, and then the chip resets. A load written after
// the feed waits for the next feed or reset (the firmware's restart relies on that: system.c hrc_restart).
static uint64_t wdt_expiry(const hrc7000_t *s)
{
	if (!s->wdt_en)
		return UINT64_MAX;
	uint64_t left = (1ull << 35) - (s->wdt_count & ((1ull << 35) - 1));
	uint32_t rst = s->wdt_rst_load & 0x03FFFFFFu;
	return s->wdt_start_cycle + (left + (0x04000000u - rst)) * WDT_CYCLES_PER_TICK;
}

static uint32_t wdt_read(const hrc7000_t *s, uint32_t off)
{
	switch (off) {
	case 0x00: return s->wdt_unlocked ? 0 : 1;   // LOCK reads 1 while locked
	case 0x04: return (uint32_t)(s->wdt_load >> 32) & 7;
	case 0x08: return (uint32_t)s->wdt_load;
	case 0x0C: return s->wdt_rst_load;
	case 0x10: return s->wdt_en;
	}
	return 0;
}

static void wdt_write(hrc7000_t *s, uint32_t off, uint32_t v)
{
	if (off == 0x00) {
		s->wdt_unlocked = v == WDT_KEY;
		return;
	}
	if (off == 0x14) {   // KNOCK is accepted without the key
		if (v == WDT_KNOCK) {
			s->wdt_start_cycle = s->cpu.cycles;
			s->wdt_count = s->wdt_load;
			s->wdt_feeds++;
			resched(s);
		}
		return;
	}
	if (!s->wdt_unlocked)
		return;
	switch (off) {
	case 0x04: s->wdt_load = (s->wdt_load & 0xFFFFFFFFull) | ((uint64_t)(v & 7) << 32); break;
	case 0x08: s->wdt_load = (s->wdt_load & ~0xFFFFFFFFull) | v; break;
	case 0x0C: s->wdt_rst_load = v; break;
	case 0x10:
		if ((v & 1) && !s->wdt_en)
			s->wdt_start_cycle = s->cpu.cycles;
		s->wdt_en = v & 1;
		break;
	}
	resched(s);
}

// ---- GPIO -----------------------------------------------------------------------------------------------------

static uint32_t gpio_ext(hrc7000_t *s, unsigned bank)
{
	hrc_gpio_t *g = &s->gpio[bank];
	uint32_t in = s->board.gpio_in ? s->board.gpio_in(s->board.ctx, bank) : 0xFFFFFFFFu;

	return (g->dr & g->ddr) | (in & ~g->ddr);
}

static void gpio_scan(hrc7000_t *s)
{
	for (unsigned bank = 0; bank < 3; bank++) {
		hrc_gpio_t *g = &s->gpio[bank];
		uint32_t ext = gpio_ext(s, bank), changed = ext ^ g->last_ext;
		uint32_t rise = changed & ext, fall = changed & ~ext;
		// Edge-type pins: both edges, or the edge POLARITY names (1 = rising). Level-type pins follow the level.
		uint32_t edge = (g->bothedge & changed) | (~g->bothedge & ((g->polarity & rise) | (~g->polarity & fall)));
		uint32_t level = ~(ext ^ g->polarity);
		g->intstatus |= g->inten & ~g->ddr & ((g->inttype & edge) | (~g->inttype & level));
		g->last_ext = ext;
	}
	pic_set_line(s, SRC_GPIOB, (s->gpio[1].intstatus & ~s->gpio[1].intmask) != 0);
}

void hrc_gpio_changed(hrc7000_t *s)
{
	gpio_scan(s);
}

static uint32_t gpio_read(hrc7000_t *s, unsigned bank, uint32_t off)
{
	hrc_gpio_t *g = &s->gpio[bank];

	switch (off) {
	case 0x00: return g->dr;
	case 0x04: return g->ddr;
	case 0x30: return g->inten;
	case 0x34: return g->intmask;
	case 0x38: return g->inttype;
	case 0x3C: return g->polarity;
	case 0x40: return g->intstatus & ~g->intmask;
	case 0x44: return g->intstatus;
	case 0x50: return gpio_ext(s, bank);
	case 0x78: return g->bothedge;
	}
	return 0;
}

static void gpio_write(hrc7000_t *s, unsigned bank, uint32_t off, uint32_t v)
{
	hrc_gpio_t *g = &s->gpio[bank];

	switch (off) {
	case 0x00: g->dr = v; break;
	case 0x04: g->ddr = v; break;
	case 0x30: g->inten = v; break;
	case 0x34: g->intmask = v; break;
	case 0x38: g->inttype = v; break;
	case 0x3C: g->polarity = v; break;
	case 0x4C: g->intstatus &= ~v; break;
	case 0x78: g->bothedge = v; break;
	default: return;
	}
	if (off <= 0x04 && s->board.gpio_out)
		s->board.gpio_out(s->board.ctx, bank, g->dr, g->ddr);
	// A pin the firmware drives does not interrupt it: take the new levels as the reference.
	if (off <= 0x04)
		g->last_ext = gpio_ext(s, bank);
	gpio_scan(s);
}

// ---- UARTs ----------------------------------------------------------------------------------------------------
// 16550-style with FIFOs and a status register at +0x7C. Assumed: 16-byte FIFOs; a byte takes 10 bit times;
// receive interrupt at the trigger level or after 4 byte times without a new byte; in threshold mode (IER bit 7)
// the transmit interrupt follows "FIFO at or below its trigger level".

#define LSR_DR 0x01
#define LSR_OE 0x02
#define LSR_FE 0x08
#define LSR_BI 0x10

static uint64_t uart_byte_cycles(const hrc7000_t *s, const hrc_uart_t *u)
{
	uint32_t div = u->dll | (uint32_t)u->dlh << 8;
	return 160ull * (div ? div : 1) * s->apb_div;   // 10 bits x 16 x divisor APB ticks
}

// Overrun, and the line errors of the character that is read next
static unsigned uart_ls(const hrc_uart_t *u)
{
	return (u->lsr_err | (u->rx_count ? u->rx_flag[u->rx_head] : 0)) & 0x1E;
}

static unsigned uart_rx_trigger(const hrc_uart_t *u)
{
	static const uint8_t level[4] = { 1, 4, 8, 14 };
	return (u->fcr & 1) ? level[u->fcr >> 6] : 1;
}

static unsigned uart_tx_trigger(const hrc_uart_t *u)
{
	static const uint8_t level[4] = { 0, 2, 4, 8 };
	return level[(u->fcr >> 4) & 3];
}

static bool uart_rx_timeout(const hrc7000_t *s, const hrc_uart_t *u)
{
	return u->rx_count > 0 && s->cpu.cycles - u->rx_last_cycle >= 4 * uart_byte_cycles(s, u);
}

static bool uart_tx_irq(const hrc_uart_t *u)
{
	if (!(u->ier & 0x02))
		return false;
	return (u->ier & 0x80) ? u->tx_level <= uart_tx_trigger(u) : u->thre_latch;
}

static void uart_lines(hrc7000_t *s)
{
	for (unsigned p = 0; p < 2; p++) {
		hrc_uart_t *u = &s->uart[p];
		bool rx = (u->ier & 0x01) && (u->rx_count >= uart_rx_trigger(u) || uart_rx_timeout(s, u));
		bool ls = (u->ier & 0x04) && uart_ls(u);
		pic_set_line(s, p ? SRC_UART1 : SRC_UART0, rx || ls || uart_tx_irq(u));
	}
}

// ---- The receive line, bit by bit ---------------------------------------------------------------------------
//
// A character from the host is on the wire for ten bit times. The receiver finds a falling edge, reads the line
// in the middle of each of the ten bit times that follow at its own rate, and takes what it read: a good
// character when the stop bit is high, a flagged one (framing error) when it is low, a break when all of it was
// low. That one mechanism gives the three things the DM-32UV's shared line does (hardware-dm32.md 6.2): every
// 0 bit from the host reads as PTT down, a held PTT reads as one break and no good byte, and a host at another
// bit rate reads as flagged characters.
// History kept: the host's current character and the one before, and the last change of the hold. A host more
// than about twice as fast as the receiver is read from that much only.

enum { R_IDLE, R_CHAR, R_MARK };

static uint64_t uart_bit_cycles(const hrc7000_t *s, const hrc_uart_t *u)
{
	return uart_byte_cycles(s, u) / 10;
}

static bool host_level(const hrc_uart_t *u, uint64_t t)
{
	if (u->w_valid && t >= u->w_start && t < u->w_start + 10 * u->w_bit)
		return (u->w_bits >> ((t - u->w_start) / u->w_bit)) & 1;
	if (u->wp_valid && t >= u->wp_start && t < u->wp_start + 10 * u->wp_bit)
		return (u->wp_bits >> ((t - u->wp_start) / u->wp_bit)) & 1;
	return true;
}

static bool line_level(const hrc_uart_t *u, uint64_t t)
{
	bool held = t >= u->held_since ? u->held_low : !u->held_low;
	return !held && host_level(u, t);
}

// The host's next byte goes on the wire at `start`.
static void frame_load(const hrc7000_t *s, hrc_uart_t *u, uint64_t start)
{
	uint8_t b = u->in[u->in_pos++];

	if (u->in_pos == u->in_len)
		u->in_pos = u->in_len = 0;
	u->w_valid = true;
	u->w_start = start;
	u->w_bit = u->host_bit ? u->host_bit : uart_bit_cycles(s, u);
	u->w_bits = (uint16_t)(0x200u | (unsigned)b << 1);
	if (u->held_low)
		u->rx_masked++;
}

// Looks from time t for the start of the next character.
static void uart_hunt(const hrc7000_t *s, hrc_uart_t *u, uint64_t t)
{
	bool in_frame;
	unsigned i;
	uint64_t start;

	if (u->r_state == R_CHAR)
		return;
	if (t < u->r_from)
		t = u->r_from;
	u->r_wait = UINT64_MAX;
	in_frame = u->w_valid && t >= u->w_start && t < u->w_start + 10 * u->w_bit;
	i = in_frame ? (unsigned)((t - u->w_start) / u->w_bit) : 0;
	if (u->r_state == R_MARK) {              // after a break the line has to rise first
		if (u->held_low)
			return;                          // when the key is let go
		if (in_frame && !((u->w_bits >> i) & 1)) {
			while (!((u->w_bits >> i) & 1))  // bit 9, the stop bit, is high
				i++;
			u->r_wait = u->w_start + i * u->w_bit;
			return;
		}
		u->r_state = R_IDLE;
	}
	if (u->held_low) {
		start = t;
	} else if (in_frame) {
		while (i < 10 && ((u->w_bits >> i) & 1))
			i++;
		if (i == 10)
			return;                          // nothing low is left of this character
		start = u->w_start + i * u->w_bit;
		if (start < t)
			start = t;
	} else {
		return;
	}
	u->r_state = R_CHAR;
	u->r_start = start;
	u->r_bit = uart_bit_cycles(s, u);
	u->r_done = start + 19 * u->r_bit / 2;   // the middle of the stop bit
}

static void uart_rx_push(hrc_uart_t *u, uint8_t b, uint8_t flag)
{
	if (u->rx_count == HRC_UART_FIFO) {
		u->lsr_err |= LSR_OE;
		u->overruns++;
		return;
	}
	unsigned at = (u->rx_head + u->rx_count++) % HRC_UART_FIFO;
	u->rx[at] = b;
	u->rx_flag[at] = flag;
	u->rx_bytes++;
	if (flag)
		u->rx_flagged++;
	if (flag & LSR_BI)
		u->rx_breaks++;
}

// The character that began at r_start is complete: read its ten bit times.
static void uart_char_done(hrc_uart_t *u)
{
	unsigned bits = 0;

	for (unsigned k = 0; k < 10; k++)
		if (line_level(u, u->r_start + (2 * k + 1) * u->r_bit / 2))
			bits |= 1u << k;
	u->r_from = u->r_done;
	u->r_state = R_IDLE;
	if (bits & 1)
		return;                              // the line was high again by the middle of the start bit: no character
	uint8_t data = (uint8_t)(bits >> 1);
	uint8_t flag = (bits & 0x200) ? 0 : LSR_FE;
	if (flag && !data) {
		flag |= LSR_BI;
		u->r_state = R_MARK;
	}
	uart_rx_push(u, data, flag);
	u->rx_last_cycle = u->r_done;
}

static void uart_rx_advance(const hrc7000_t *s, hrc_uart_t *u, uint64_t now)
{
	for (;;) {
		uint64_t w_end = u->w_valid ? u->w_start + 10 * u->w_bit : UINT64_MAX;
		uint64_t done = u->r_state == R_CHAR ? u->r_done : UINT64_MAX;
		uint64_t te = done <= w_end ? done : w_end;

		if (u->r_wait < te)
			te = u->r_wait;
		if (te > now)
			return;
		if (te == done) {
			uart_char_done(u);
		} else if (te == w_end) {            // the host's character has left the wire; its next one follows at once
			u->wp_valid = true;
			u->wp_start = u->w_start;
			u->wp_bit = u->w_bit;
			u->wp_bits = u->w_bits;
			u->w_valid = false;
			if (u->in_pos < u->in_len)
				frame_load(s, u, te);
		}
		uart_hunt(s, u, te);
	}
}

// Moves what is due: host characters through the receiver into the receive FIFO, sent bytes out of the transmit FIFO.
static void uart_advance(hrc7000_t *s)
{
	uint64_t now = s->cpu.cycles;

	for (unsigned p = 0; p < 2; p++) {
		hrc_uart_t *u = &s->uart[p];
		uint64_t byte = uart_byte_cycles(s, u);
		uart_rx_advance(s, u, now);
		while (u->tx_level > 0 && now >= u->tx_next_cycle) {
			u->tx_level--;
			u->tx_next_cycle += byte;
			if (u->tx_level == 0)
				u->thre_latch = true;
		}
	}
	uart_lines(s);
}

static uint64_t uart_next(const hrc7000_t *s)
{
	uint64_t next = UINT64_MAX;

	for (unsigned p = 0; p < 2; p++) {
		const hrc_uart_t *u = &s->uart[p];
		if (u->r_state == R_CHAR && u->r_done < next)
			next = u->r_done;
		if (u->w_valid && u->in_pos < u->in_len && u->w_start + 10 * u->w_bit < next)
			next = u->w_start + 10 * u->w_bit;
		if (u->r_wait < next)
			next = u->r_wait;
		if (u->tx_level > 0 && u->tx_next_cycle < next)
			next = u->tx_next_cycle;
		if (u->rx_count > 0 && u->rx_count < uart_rx_trigger(u) && !uart_rx_timeout(s, u)) {
			uint64_t t = u->rx_last_cycle + 4 * uart_byte_cycles(s, u);
			if (t < next)
				next = t;
		}
	}
	return next;
}

void hrc_uart_rx(hrc7000_t *s, unsigned port, const uint8_t *data, size_t len)
{
	hrc_uart_t *u = &s->uart[port & 1];

	if (!len)
		return;
	if (u->in_len + len > u->in_cap) {
		size_t cap = (u->in_len + len) * 2 + 64;
		uint8_t *p = realloc(u->in, cap);
		if (!p)
			return;
		u->in = p;
		u->in_cap = cap;
	}
	uart_advance(s);                         // what was on the wire until now
	memcpy(u->in + u->in_len, data, len);
	u->in_len += len;
	if (!u->w_valid) {                       // an idle line: the first byte starts now
		frame_load(s, u, s->cpu.cycles);
		uart_hunt(s, u, s->cpu.cycles);
	}
	resched(s);
}

void hrc_uart_line_hold(hrc7000_t *s, unsigned port, bool low)
{
	hrc_uart_t *u = &s->uart[port & 1];

	if (u->held_low == low)
		return;
	uart_advance(s);
	u->held_low = low;
	u->held_since = s->cpu.cycles;
	uart_hunt(s, u, s->cpu.cycles);
	resched(s);
}

bool hrc_uart_line_low(hrc7000_t *s, unsigned port)
{
	hrc_uart_t *u = &s->uart[port & 1];

	uart_rx_advance(s, u, s->cpu.cycles);
	return !line_level(u, s->cpu.cycles);
}

void hrc_uart_host_baud(hrc7000_t *s, unsigned port, uint32_t baud)
{
	s->uart[port & 1].host_bit = baud ? (HRC_CPU_HZ + baud / 2) / baud : 0;
}

static uint32_t uart_read(hrc7000_t *s, unsigned p, uint32_t off)
{
	hrc_uart_t *u = &s->uart[p];
	uint32_t v = 0;

	uart_advance(s);
	switch (off) {
	case 0x00:
		if (u->lcr & 0x80)
			return u->dll;
		if (u->rx_count) {
			v = u->rx[u->rx_head];
			u->rx_head = (u->rx_head + 1) % HRC_UART_FIFO;
			u->rx_count--;
		}
		break;
	case 0x04: return (u->lcr & 0x80) ? u->dlh : u->ier;
	case 0x08: {
		bool rx = u->rx_count >= uart_rx_trigger(u);
		v = (u->fcr & 1) ? 0xC0 : 0;
		if ((u->ier & 0x04) && uart_ls(u)) {
			v |= 0x06;
		} else if ((u->ier & 0x01) && rx) {
			v |= 0x04;
		} else if ((u->ier & 0x01) && uart_rx_timeout(s, u)) {
			v |= 0x0C;
		} else if (uart_tx_irq(u)) {
			v |= 0x02;
			u->thre_latch = false;   // reading it as the source clears it
		} else {
			v |= 0x01;
		}
		break;
	}
	case 0x0C: return u->lcr;
	case 0x10: return u->mcr;
	case 0x14:
		v = (u->rx_count ? LSR_DR : 0) | uart_ls(u) | (u->tx_level == 0 ? 0x60 : 0);
		u->lsr_err = 0;                      // reading the register clears the error bits it showed
		if (u->rx_count)
			u->rx_flag[u->rx_head] = 0;
		break;
	case 0x18: return 0;
	case 0x7C:
		return (u->tx_level < HRC_UART_FIFO ? 0x02 : 0) | (u->tx_level == 0 ? 0x04 : 0) |
		       (u->rx_count ? 0x08 : 0) | (u->rx_count == HRC_UART_FIFO ? 0x10 : 0);
	default: return 0;
	}
	uart_lines(s);
	resched(s);
	return v;
}

// A byte into the transmit FIFO; dropped when the FIFO is full.
static bool uart_send(hrc7000_t *s, unsigned p, uint8_t v)
{
	hrc_uart_t *u = &s->uart[p];

	if (u->tx_level >= HRC_UART_FIFO)
		return false;
	if (u->tx_level++ == 0)
		u->tx_next_cycle = s->cpu.cycles + uart_byte_cycles(s, u);
	u->tx_bytes++;
	u->thre_latch = false;
	if (s->board.uart_tx)
		s->board.uart_tx(s->board.ctx, p, v);
	return true;
}

static void uart_write(hrc7000_t *s, unsigned p, uint32_t off, uint32_t v)
{
	hrc_uart_t *u = &s->uart[p];

	uart_advance(s);
	switch (off) {
	case 0x00:
		if (u->lcr & 0x80) {
			u->dll = (uint8_t)v;
			break;
		}
		uart_send(s, p, (uint8_t)v);
		break;
	case 0x04:
		if (u->lcr & 0x80) {
			u->dlh = (uint8_t)v;
			break;
		}
		if ((v & 0x02) && !(u->ier & 0x02) && u->tx_level == 0)
			u->thre_latch = true;
		u->ier = (uint8_t)v;
		break;
	case 0x08:
		u->fcr = (uint8_t)v;
		if (v & 0x02)
			u->rx_head = u->rx_count = 0;
		if (v & 0x04)
			u->tx_level = 0;
		break;
	case 0x0C: u->lcr = (uint8_t)v; break;
	case 0x10: u->mcr = (uint8_t)v; break;
	default: return;
	}
	uart_lines(s);
	resched(s);
}

// ---- SPI masters ---------------------------------------------------------------------------------------------
// Two ports of the DesignWare kind (register layout: hardware-dm32.md 3.2): SPI0 with the data flash, whose chip
// select is a GPIO the firmware drives, and the program flash controller's port at 0x04000000, whose chip
// select is the port's own. CTRLR0 bits 9:8 choose the mode: 0 send and receive, 1 send only, 2 receive only,
// 3 send what is in the FIFO, then receive CTRLR1 + 1 frames. Frames move while the port is enabled and SER
// selects a slave.
// The port's own chip select is active from the first frame after SER is set until SER is cleared or the port
// is disabled. That is taken from how RadioFoundry's stub, which reads this flash on the radio, drives the port:
// SER set, the command byte alone, a wait for its answer, the rest in bursts with pauses, SER cleared. A select
// that followed the transmit FIFO, as on the usual part of this kind, would end the command after one byte.
// Assumed: a frame takes no time; both FIFOs are HRC_SSI_FIFO deep; a threshold above the depth is not taken
// (how software finds the depth on this kind of port); in the receiving modes the port waits while the receive
// FIFO is full (counted in rx_waits: zero means the question did not come up).

#define SSI_CTRLR0 0x00u
#define SSI_CTRLR1 0x04u
#define SSI_SSIENR 0x08u
#define SSI_SER    0x10u
#define SSI_TXFTLR 0x18u
#define SSI_RXFTLR 0x1Cu
#define SSI_TXFLR  0x20u
#define SSI_RXFLR  0x24u
#define SSI_SR     0x28u
#define SSI_DR     0x60u

static bool xip_quad(const hrc7000_t *s) { return sys_get(s, QUAD_ENABLE) & 1; }

// Execute in place works in quad mode, and in the single-bit mode the controller has after a reset as long as
// the flash clock is slow enough. Measured (hardware-dm32.md 1.1): single-bit at 168 MHz / 4 works, at 168 MHz / 2
// the radio stays dark. Assumed: the limit is 50 MHz, the usual one for a plain read on this kind of part.
static bool xip_ok(const hrc7000_t *s)
{
	uint32_t div = sys_get(s, LCSFC_BAUDR);

	if (xip_quad(s))
		return true;
	return div && HRC_CPU_HZ / s->cpu_div / div <= 50000000u;
}

static void xip_update(hrc7000_t *s)
{
	s->flash_region->size = xip_ok(s) ? HRC_FLASH_SIZE : 0;
}

static void ssi_select(hrc7000_t *s, unsigned n, bool on)
{
	hrc_ssi_t *p = &s->ssi[n];

	if (p->selected == on)
		return;
	p->selected = on;
	if (n == 1 && s->board.pflash_select)
		s->board.pflash_select(s->board.ctx, on);
	if (n == 2 && on)
		s->efuse_at = 0;   // assumed: every chip select starts at the first byte
}

static uint8_t ssi_frame(hrc7000_t *s, unsigned n, uint8_t out)
{
	s->ssi[n].frames++;
	if (n == 0)
		return s->board.spi0_xfer ? s->board.spi0_xfer(s->board.ctx, out) : 0xFF;
	if (n == 2)   // the eFuse: eight bytes, one a frame (hardware-dm1801pro.md 6.3). Assumed: they repeat
		return s->efuse[s->efuse_at++ % sizeof s->efuse];
	if (xip_quad(s)) {   // assumed: in quad mode the port belongs to the controller and software reaches nothing
		s->pflash_port_in_quad++;
		return 0xFF;
	}
	return s->board.pflash_xfer ? s->board.pflash_xfer(s->board.ctx, out) : 0xFF;
}

static void ssi_rx_push(hrc_ssi_t *p, uint8_t v)
{
	if (p->rx_count == HRC_SSI_FIFO) {
		p->rx_overflows++;
		return;
	}
	p->rx[(p->rx_head + p->rx_count++) % HRC_SSI_FIFO] = v;
}

static void ssi_pump(hrc7000_t *s, unsigned n)
{
	hrc_ssi_t *p = &s->ssi[n];
	uint32_t mode = (p->reg[SSI_CTRLR0 / 4] >> 8) & 3;

	if (!(p->reg[SSI_SSIENR / 4] & 1) || !p->reg[SSI_SER / 4])
		return;
	while (p->tx_count) {
		ssi_select(s, n, true);
		uint8_t out = p->tx[p->tx_head];
		p->tx_head = (p->tx_head + 1) % HRC_SSI_FIFO;
		p->tx_count--;
		uint8_t in = ssi_frame(s, n, out);
		if (mode == 0)
			ssi_rx_push(p, in);
		if (p->tx_count == 0 && mode >= 2)
			p->rx_left = (p->reg[SSI_CTRLR1 / 4] & 0xFFFF) + 1;
	}
	if (p->rx_left && p->rx_count == HRC_SSI_FIFO)
		p->rx_waits++;
	while (p->rx_left && p->rx_count < HRC_SSI_FIFO) {
		ssi_rx_push(p, ssi_frame(s, n, 0));
		p->rx_left--;
	}
}

// ---- The real-time clock and the I2C master it is on (hardware-dm32.md 3.3) ----

#define RTC_SEC 0x00
#define RTC_MIN 0x01
#define RTC_HOUR 0x02
#define RTC_DAY_L 0x03
#define RTC_DAY_H 0x04
#define RTC_LOAD_SEC 0x0C
#define RTC_LOAD_MIN 0x0D
#define RTC_LOAD_HOUR 0x0E
#define RTC_LOAD_DAY_L 0x0F
#define RTC_LOAD_DAY_H 0x10
#define RTC_CCR 0x11          // bit 0 interrupt enable, bit 1 run, bit 2 load (clears itself)
#define RTC_LOAD_VSTAT 0x12   // bit 0: the time is valid
#define RTC_ADDR 0x70

uint64_t hrc_rtc_seconds(const hrc7000_t *s)
{
	const hrc_rtc_t *r = &s->rtc;

	return r->base_seconds + (r->running ? (s->cpu.cycles - r->base_cycle) / HRC_CPU_HZ : 0);
}

void hrc_rtc_set(hrc7000_t *s, uint64_t seconds)
{
	hrc_rtc_t *r = &s->rtc;

	r->base_seconds = seconds;
	r->base_cycle = s->cpu.cycles;
	r->running = true;
	r->reg[RTC_CCR] = 0x02;
	r->reg[RTC_LOAD_VSTAT] = 0x01;
}

static uint8_t rtc_read(const hrc7000_t *s, uint8_t reg)
{
	uint64_t t = hrc_rtc_seconds(s);
	uint32_t day = (uint32_t)(t / 86400u) & 0xFFFF, in_day = (uint32_t)(t % 86400u);

	switch (reg) {
	case RTC_SEC: return (uint8_t)(in_day % 60);
	case RTC_MIN: return (uint8_t)(in_day / 60 % 60);
	case RTC_HOUR: return (uint8_t)(in_day / 3600);
	case RTC_DAY_L: return (uint8_t)day;
	case RTC_DAY_H: return (uint8_t)(day >> 8);
	}
	return reg < sizeof s->rtc.reg ? s->rtc.reg[reg] : 0xFF;
}

static void rtc_write(hrc7000_t *s, uint8_t reg, uint8_t v)
{
	hrc_rtc_t *r = &s->rtc;

	if (reg != RTC_CCR) {
		// What the notes name is kept; anything else is kept too where there is room, and counted: the
		// alarm registers and the soft reset are named in the notes without their numbers.
		if (reg < RTC_LOAD_SEC || reg > RTC_LOAD_VSTAT)
			r->other_writes++;
		if (reg > RTC_DAY_H && reg < sizeof r->reg)   // assumed: the current time cannot be written directly
			r->reg[reg] = v;
		return;
	}
	if (v & 0x04) {
		r->base_seconds = (uint64_t)(r->reg[RTC_LOAD_DAY_L] | r->reg[RTC_LOAD_DAY_H] << 8) * 86400u +
		                  (r->reg[RTC_LOAD_HOUR] & 0x1F) * 3600u + (r->reg[RTC_LOAD_MIN] & 0x3F) * 60u +
		                  (r->reg[RTC_LOAD_SEC] & 0x3F);
		r->base_cycle = s->cpu.cycles;   // assumed: a load starts a new second
		r->loads++;
	} else if (!(v & 0x02) != !r->running) {
		r->base_seconds = hrc_rtc_seconds(s);
		r->base_cycle = s->cpu.cycles;
	}
	r->running = v & 0x02;
	r->reg[RTC_CCR] = v & 0x03;
}

#define I2C_CON 0x00
#define I2C_TAR 0x04
#define I2C_DATA_CMD 0x10
#define I2C_FS_SCL_HCNT 0x1C
#define I2C_FS_SCL_LCNT 0x20
#define I2C_INTR_MASK 0x30
#define I2C_RX_TL 0x38
#define I2C_TX_TL 0x3C
#define I2C_CLR_INTR 0x40
#define I2C_ENABLE 0x6C
#define I2C_STATUS 0x70
#define I2C_ENABLE_STATUS 0x9C
#define I2C_START 0xA0

// Sends what is queued once the port is enabled and started. Assumed: a transfer takes no time.
static void i2c_pump(hrc7000_t *s)
{
	hrc_i2c_t *p = &s->i2c2;
	bool rtc = (p->tar & 0x7F) == RTC_ADDR;

	if (!p->enable || !p->start || !p->tx_count)
		return;
	p->transfers++;
	for (unsigned k = 0; k < p->tx_count; k++) {
		uint16_t w = p->tx[k];

		if (w & 0x100) {   // a read
			uint8_t v = 0xFF;   // assumed: what a bus with no device on it reads as
			if (rtc)
				v = rtc_read(s, s->rtc.pointer++);
			else
				p->no_device++;
			if (p->rx_count < HRC_I2C_FIFO)
				p->rx[(p->rx_head + p->rx_count++) % HRC_I2C_FIFO] = v;
			else
				p->rx_overflows++;
			p->bytes_read++;
		} else {
			if (!rtc)
				p->no_device++;
			else if (p->first)
				s->rtc.pointer = (uint8_t)w;
			else
				rtc_write(s, s->rtc.pointer++, (uint8_t)w);
			p->first = false;
			p->bytes_written++;
		}
	}
	p->tx_count = 0;
}

static uint32_t i2c_read(hrc7000_t *s, uint32_t off)
{
	hrc_i2c_t *p = &s->i2c2;

	switch (off) {
	case I2C_CON: return p->con;
	case I2C_TAR: return p->tar;
	case I2C_DATA_CMD: {
		uint8_t v = 0;
		if (p->rx_count) {
			v = p->rx[p->rx_head];
			p->rx_head = (p->rx_head + 1) % HRC_I2C_FIFO;
			p->rx_count--;
		}
		return v;
	}
	case I2C_FS_SCL_HCNT: return p->hcnt;
	case I2C_FS_SCL_LCNT: return p->lcnt;
	case I2C_INTR_MASK: return p->intr_mask;
	case I2C_RX_TL: return p->rx_tl;
	case I2C_TX_TL: return p->tx_tl;
	case I2C_ENABLE: return p->enable;
	case I2C_STATUS:   // activity (never: a transfer takes no time), transmit FIFO not full and empty, receive FIFO not empty and full
		return (p->tx_count < HRC_I2C_FIFO ? 0x02 : 0) | (p->tx_count == 0 ? 0x04 : 0) | (p->rx_count ? 0x08 : 0) |
		       (p->rx_count == HRC_I2C_FIFO ? 0x10 : 0);
	case I2C_ENABLE_STATUS: return p->enable;
	case I2C_START: return p->start;
	}
	return 0;   // CLR_INTR and the rest: nothing pending
}

static void i2c_write(hrc7000_t *s, uint32_t off, uint32_t v)
{
	hrc_i2c_t *p = &s->i2c2;

	switch (off) {
	case I2C_CON: p->con = v; return;
	case I2C_TAR: p->tar = v; return;
	case I2C_DATA_CMD:
		if (!p->enable)
			return;   // a disabled port takes no data
		if (p->tx_count < HRC_I2C_FIFO)
			p->tx[p->tx_count++] = (uint16_t)(v & 0x1FF);
		else
			p->tx_overflows++;
		i2c_pump(s);
		return;
	case I2C_FS_SCL_HCNT: p->hcnt = v; return;
	case I2C_FS_SCL_LCNT: p->lcnt = v; return;
	case I2C_INTR_MASK: p->intr_mask = v; return;
	case I2C_RX_TL: p->rx_tl = v; return;
	case I2C_TX_TL: p->tx_tl = v; return;
	case I2C_ENABLE:
		p->enable = v & 1;
		if (!p->enable)
			p->tx_count = 0;   // assumed: what was not sent is dropped; what was received stays to be read
		p->first = true;
		return;
	case I2C_START:
		if ((v & 1) && !p->start)
			p->first = true;
		p->start = v & 1;
		i2c_pump(s);
		return;
	}
}

static uint32_t ssi_read(hrc7000_t *s, unsigned n, uint32_t off)
{
	hrc_ssi_t *p = &s->ssi[n];

	switch (off) {
	case SSI_TXFLR: return p->tx_count;
	case SSI_RXFLR: return p->rx_count;
	case SSI_SR:   // busy, transmit FIFO not full, transmit FIFO empty, receive FIFO not empty, receive FIFO full
		return ((p->tx_count || p->rx_left) ? 0x01 : 0) | (p->tx_count < HRC_SSI_FIFO ? 0x02 : 0) |
		       (p->tx_count == 0 ? 0x04 : 0) | (p->rx_count ? 0x08 : 0) | (p->rx_count == HRC_SSI_FIFO ? 0x10 : 0);
	case SSI_DR: {
		uint8_t v = 0xFF;
		if (p->rx_count) {
			v = p->rx[p->rx_head];
			p->rx_head = (p->rx_head + 1) % HRC_SSI_FIFO;
			p->rx_count--;
			ssi_pump(s, n);   // room again for a receive that was waiting
		}
		return v;
	}
	}
	return off / 4 < 0x20 ? p->reg[off / 4] : 0;
}

static void ssi_write(hrc7000_t *s, unsigned n, uint32_t off, uint32_t v)
{
	hrc_ssi_t *p = &s->ssi[n];

	switch (off) {
	case SSI_DR:
		if (!(p->reg[SSI_SSIENR / 4] & 1))
			return;   // a disabled port takes no data
		if (p->tx_count < HRC_SSI_FIFO)
			p->tx[(p->tx_head + p->tx_count++) % HRC_SSI_FIFO] = (uint8_t)v;
		ssi_pump(s, n);
		return;
	case SSI_TXFTLR:
	case SSI_RXFTLR:
		if (v < HRC_SSI_FIFO)
			p->reg[off / 4] = v;
		return;
	case SSI_SSIENR:
		p->reg[off / 4] = v & 1;
		if (!(v & 1)) {   // disabling empties both FIFOs and ends a transfer
			p->tx_head = p->tx_count = p->rx_head = p->rx_count = 0;
			p->rx_left = 0;
			ssi_select(s, n, false);
		}
		return;
	}
	if (off / 4 < 0x20)
		p->reg[off / 4] = v;
	if (off == SSI_SER) {
		if (v) {
			ssi_pump(s, n);
		} else {
			p->rx_left = 0;
			ssi_select(s, n, false);
		}
	}
}

// ---- ADC ------------------------------------------------------------------------------------------------------
// A conversion finishes at once: START sets the done bit of every channel in CH_VLD and fills its data word
// (10 bits; the odd channel of a pair in bits 25:16).

static void adc_write(hrc7000_t *s, uint32_t off, uint32_t v)
{
	if (off == 0x0C) {   // INTR_STA: write ones to clear
		s->adc_reg[3] &= ~v;
		return;
	}
	if (off / 4 < 0x20)
		s->adc_reg[off / 4] = v;
	if (off == 0x14 && (v & 1)) {
		uint32_t valid = s->adc_reg[0x24 / 4];
		for (unsigned ch = 0; ch < 16; ch++) {
			if (!((valid >> ch) & 1))
				continue;
			uint32_t raw = (s->board.adc_read ? s->board.adc_read(s->board.ctx, ch) : 0) & 0x3FF;
			uint32_t *d = &s->adc_reg[(0x30 + 4 * (ch >> 1)) / 4];
			*d = (ch & 1) ? (*d & 0x0000FFFFu) | raw << 16 : (*d & 0xFFFF0000u) | raw;
			s->adc_reg[3] |= 1u << ch;
		}
	}
}

// ---- System registers -----------------------------------------------------------------------------------------
// Storage, but for the clock manager (above), the flash controller's two mode registers and the reset register.
// SYS_SOFT_RSTN holds low-active resets; bits 8 and 7 are the CPU's and the system's (hardware-dm32.md 1.1).
// Assumed: they read as set after a reset, and a write that clears either one resets the chip.

static uint32_t sys_read(hrc7000_t *s, uint32_t off, unsigned size)
{
	uint32_t reg = off & ~3u, v;

	if (reg == AUDIO_CONTROL)
		audio_advance(s);
	v = sys_get(s, reg);
	if (reg == AUDIO_CONTROL) {
		// Full while fewer than 64 bytes are free: one push fits or it does not.
		v &= ~AUD_RING_FULL;
		if (s->audio.ring_count > HRC_PROMPT_RING / 2)
			v |= AUD_RING_FULL;
	}
	if (reg == CLK_MGR_CTRL) {
		v &= 0x3FFFFFFFu;
		v |= 1u << 30;
		if ((v & CTRL_PLL_GO) && s->cpu.cycles >= s->pll_lock_at)
			v |= 1u << 31;
	}
	v >>= 8 * (off & 3);
	return size == 4 ? v : v & ((1u << (8 * size)) - 1);
}

static void sys_write(hrc7000_t *s, uint32_t off, unsigned size, uint32_t v)
{
	uint32_t reg = off & ~3u, old = sys_get(s, reg);

	if (reg == AUDIO_CONTROL || reg == LINEOUT_CTRL)
		audio_advance(s);   // what was played until now was played under the old setting
	for (unsigned i = 0; i < size && off + i < HRC_SYS_SIZE; i++)
		s->sys[off + i] = (uint8_t)(v >> (8 * i));
	uint32_t now = sys_get(s, reg);

	switch (reg) {
	case AUDIO_CONTROL:
		now &= ~AUD_RING_FULL;
		sys_set(s, reg, now);
		audio_control_written(s, old, now);
		break;
	case INTERP_CLEAR:
		audio_irq_clear(s, now);
		sys_set(s, reg, 0);   // write 1 to clear: nothing is kept
		break;
	case SYS_SOFT_RSTN:
		if ((now & RSTN_RUN) != RSTN_RUN)
			s->soft_reset_pending = true;
		break;
	case CLK_MGR_CTRL:
		if ((now & CTRL_PLL_GO) && !(old & CTRL_PLL_GO))
			s->pll_lock_at = s->cpu.cycles + HRC_CPU_HZ / 10000;
		if ((old & CTRL_SOC_OSC) && !(now & CTRL_SOC_OSC) &&
		    (!(now & CTRL_PLL_GO) || s->cpu.cycles < s->pll_lock_at))
			s->clock_switch_unlocked++;
		clock_update(s);
		break;
	case CLK_MGR_PLL:
	case CLK_MGR_DIV:
		clock_update(s);
		break;
	case LCSFC_BAUDR:
	case QUAD_ENABLE:
		xip_update(s);
		break;
	default:
		return;
	}
	if (s->soft_reset_pending)
		s->cpu.stop_request = true;
	resched(s);
}

// ---- Bus ------------------------------------------------------------------------------------------------------

static void unmapped(hrc7000_t *s, uint32_t addr, unsigned size, bool write, uint32_t value)
{
	s->unmapped_total++;
	for (unsigned i = 0; i < s->n_unmapped; i++) {
		if (s->unmapped[i].addr == addr && s->unmapped[i].write == write) {
			s->unmapped[i].count++;
			return;
		}
	}
	if (s->n_unmapped < sizeof s->unmapped / sizeof s->unmapped[0]) {
		hrc_unmapped_t *u = &s->unmapped[s->n_unmapped++];
		u->addr = addr;
		u->pc = s->cpu.pc;
		u->size = (uint8_t)size;
		u->write = write;
		u->value = value;
		u->count = 1;
	}
}

// ---- Modem audio ----------------------------------------------------------------------------------------------
// hardware-dm32.md 9 and modem-hrc7000.md 3, 8.4. Three ways sound reaches the codec's DAC, of which two are
// modeled: the prompt FIFO (AUDIO_CONTROL bit 7), which RadioFoundry plays everything through, and the speaker
// PCM buffer the CPU refills every 10 ms (bit 5). The modem's own FM receive audio (bit 6) and its tone
// generator's sidetone (bit 3) need the modem's signal side, which is not modeled: they add nothing.
//
// The prompt FIFO is modeled as 128 bytes read at the sample rate: two pushes fill it, "full" clears as the
// 64th byte of a push has been played, which is every 4.00 ms while pushes keep coming (measured on a radio).
// It counts one entry for each bus access, whatever the width (measured: wider writes play nothing usable).
// Assumed: it plays as soon as it holds a sample; with play off it keeps what it holds; when it runs out the
// DAC gets silence. On a radio a push in the first microseconds after "full" clears can land in the half being
// played, and the chunks then play out of order: that race is not modeled (every push lands in order).
//
// The microphone buffer (bit 4): every 10 ms the modem puts 80 samples at the start of its SRAM and asks for an
// interrupt; INTERP_CLEAR takes the request back. Assumed: the first block comes 10 ms after the bit is set,
// samples are 16 bits with the low byte first (as RadioFoundry reads them), and the speaker buffer at 0xA0
// works the same way in the other direction, a block being played in the 10 ms after it was taken.

#define AUDIO_TICK     (HRC_CPU_HZ / HRC_AUDIO_HZ)
#define PCM_PERIOD     (HRC_CPU_HZ / 100)
#define PROMPT_FIFO    0x980u     // in the modem buffer page
#define PROMPT_PUSH    64u
#define CODEC_BASE     0x9C0u     // the codec's byte registers, in the same page (hardware-dm32.md 9.1)
#define CODEC_SIZE     0x40u
#define CODEC_CR_DAC   0x0Du      // bit 7 mutes the DAC
#define CODEC_CR_ADC   0x0Fu      // bit 7 mutes the microphone
#define CODEC_GCR_DACL 0x1Fu      // bits 5:0: 0..31 = 0..-31 dB, 63..32 = +1..+32 dB
#define CODEC_GCR_ADCL 0x25u      // bits 5:0: 0..42 dB
#define PCM_MIC_OFF    0x00u      // in the modem SRAM
#define PCM_SPK_OFF    0xA0u

// 4096 * 10^(n / 20) for n = 0..42 dB. A table, so that every host computes the same samples.
static const int32_t gain_q12[43] = {
	4096, 4596, 5157, 5786, 6492, 7284, 8173, 9170, 10289, 11544, 12953, 14533, 16306, 18296, 20529, 23034,
	25844, 28997, 32536, 36506, 40960, 45958, 51566, 57858, 64917, 72838, 81726, 91698, 102887, 115441, 129527,
	145332, 163065, 182962, 205286, 230335, 258440, 289975, 325357, 365056, 409600, 459579, 515656,
};

static int16_t audio_gain(int32_t v, int db)
{
	int64_t x = v;

	if (db > 42)
		db = 42;
	if (db < -42)
		db = -42;
	x = db >= 0 ? x * gain_q12[db] / 4096 : x * 4096 / gain_q12[-db];
	return x > 32767 ? 32767 : x < -32768 ? -32768 : (int16_t)x;
}

// ---- The modem's FM transmitter (modem-hrc7000.md 8) --------------------------------------------------------------
// In FM the modem modulates: the voice from the codec's ADC, held by its limiter, and the sub-audio tone it makes
// itself go to the RF chip as one signal. From RadioFoundry's measurements:
//   the limiter        the voice's peak deviation is 12.9 Hz x the limiter (FM_DEV_COEF bits 23:16) x the transmit
//                      coefficient (bits 7:0) at 25 kHz: 1.65 kHz at 4 x 0x20, 2.48 kHz at 4 x 0x30, 3.18 kHz at
//                      8 x 0x20
//   the CTCSS tone     its address in CTCSS_ADDR bits 7:0 (the datasheet's table 59), or any tone as a step of
//                      1/65.536 Hz in USER_DEFINE_CTC with bit 31; on with FM_MOD bit 3. Its deviation is 7.5 Hz
//                      for each step of SUBVOICE_COEF bits 15:8, at both bandwidths (300 Hz at 0x28, 374 to 392 Hz
//                      at 0x32, 600 Hz at 0x50)
// Assumed, as nothing of it was measured: the limiter counts in sixteenths of the ADC's full scale and clips, so
// that below it a sample asks for 12.9 Hz x the coefficient for each sixteenth (its reset value 0x0F then lets
// everything pass, and at 0x0F nothing was seen clipped); at 12.5 kHz the same figures give half the deviation
// (one measurement fits: voice peaked at 1.3 kHz with 5 x 0x25, 1.19 kHz by this rule); the band-pass and the
// pre-emphasis are left out, so the voice is passed flat. Not modeled: DCS and its turn-off code, the reverse
// burst, DTMF and single tones (FM_TONE1 to 4), and the transmit RAM as the voice's source.
#define WORK_MODE       0x100u    // bit 7: FM
#define FM_BANDWIDTH    0x500u    // bit 3: transmit at 25 kHz
#define FM_DEV_COEF     0x504u
#define SUBVOICE_COEF   0x50Cu
#define FM_MOD          0x510u    // bit 3: CTCSS; bit 2: DCS
#define CTCSS_ADDR      0x518u
#define USER_DEFINE_CTC 0x51Cu
#define FM_PTT          0x560u

// The datasheet's table 59 as modem-hrc7000.md 8.2 gives it: the tone of each address, in tenths of a hertz.
static const uint16_t ctcss_by_addr[0x34] = {
	0,    670,  719,  744,  770,  797,  825,  854,  885,  915,  948,  974,  1000, 1035, 1072, 1109,
	1148, 1188, 1230, 1273, 1318, 1365, 1413, 1462, 1514, 1567, 1622, 1679, 1738, 1799, 1862, 1928,
	2035, 2107, 2181, 2257, 2336, 2418, 2503, 693,  625,  1598, 1655, 1713, 1773, 1835, 1899, 1966,
	1995, 2065, 2291, 2541,
};

bool hrc_fm_tx_on(const hrc7000_t *s)
{
	return s->stage != HRC_STAGE_OFF && (sys_get(s, FM_PTT) & 1) && (sys_get(s, WORK_MODE) & 0x80);
}

uint32_t hrc_fm_tx_ctcss_mhz(const hrc7000_t *s)
{
	uint32_t user = sys_get(s, USER_DEFINE_CTC), addr = sys_get(s, CTCSS_ADDR) & 0xFF;

	if (!(sys_get(s, FM_MOD) & 8))
		return 0;
	if (user & 0x80000000u)
		return (uint32_t)(((uint64_t)(user & 0x1FFFFFu) * 1000000u) / 65536u);
	return addr < 0x34 ? ctcss_by_addr[addr] * 100u : 0;
}

unsigned hrc_fm_tx_ctcss_dev_hz(const hrc7000_t *s)
{
	return ((sys_get(s, SUBVOICE_COEF) >> 8) & 0xFF) * 15 / 2;
}

bool hrc_fm_tx_dcs(const hrc7000_t *s)
{
	return sys_get(s, FM_MOD) & 4;
}

unsigned hrc_fm_tx_ceiling_hz(const hrc7000_t *s)
{
	uint32_t c = sys_get(s, FM_DEV_COEF);

	return ((c >> 16) & 0xFF) * (c & 0xFF) * 129 / (sys_get(s, FM_BANDWIDTH) & 8 ? 10 : 20);
}

int32_t hrc_fm_tx_sample(hrc7000_t *s, int16_t mic)
{
	uint32_t c = sys_get(s, FM_DEV_COEF), mhz;
	int32_t limit = (int32_t)((c >> 16) & 0xFF) * 2048, v, dev;

	if (!hrc_fm_tx_on(s))
		return 0;
	// the codec's ADC: its mute and its gain, as for the samples the CPU takes
	v = s->mbuf[CODEC_BASE + CODEC_CR_ADC] & 0x80 ? 0 : audio_gain(mic, s->mbuf[CODEC_BASE + CODEC_GCR_ADCL] & 0x3F);
	v = v > limit ? limit : v < -limit ? -limit : v;
	// 12.9 Hz for each sixteenth of full scale (2048) and each step of the coefficient: 51.6 quarter hertz
	dev = (int32_t)((int64_t)v * (int32_t)(c & 0xFF) * 516 / 20480);
	if (!(sys_get(s, FM_BANDWIDTH) & 8))
		dev /= 2;
	mhz = hrc_fm_tx_ctcss_mhz(s);
	if (mhz) {
		// each sample of 1/8000 s moves the tone on by mhz / 8 000 000 of a circle
		s->audio.fm_tone_phase += (uint32_t)(((uint64_t)mhz << 32) / 8000000u);
		dev += sine_q15(s->audio.fm_tone_phase) * (int32_t)(hrc_fm_tx_ctcss_dev_hz(s) * 4) / 32767;
	}
	return dev;
}

static void audio_sample(hrc7000_t *s)
{
	hrc_audio_t *a = &s->audio;
	int32_t v = 0;

	if (s->stage != HRC_STAGE_OFF) {
		if (sys_get(s, AUDIO_CONTROL) & AUD_RING_PLAY) {
			if (a->ring_count >= 2) {
				v += (int16_t)(a->ring[a->ring_rd] | a->ring[(a->ring_rd + 1) % HRC_PROMPT_RING] << 8);
				a->ring_rd = (a->ring_rd + 2) % HRC_PROMPT_RING;
				a->ring_count -= 2;
				a->ring_played++;
				a->ring_dry = false;
			} else if (!a->ring_dry) {
				a->ring_dry = true;
				a->ring_ran_dry++;
			}
		}
		if (a->spk_left) {
			v += a->spk[HRC_PCM_BLOCK - a->spk_left];
			a->spk_left--;
		}
		// The codec: mute, gain, and the line out the speaker hangs on
		unsigned g = s->mbuf[CODEC_BASE + CODEC_GCR_DACL] & 0x3F;
		if ((s->mbuf[CODEC_BASE + CODEC_CR_DAC] & 0x80) || !(sys_get(s, LINEOUT_CTRL) & 1))
			v = 0;
		else
			v = audio_gain(v, g < 32 ? -(int)g : 64 - (int)g);
	}
	a->samples++;
	if (v) {
		a->out_loud++;
		if ((v < 0 ? -v : v) > a->out_peak)
			a->out_peak = v < 0 ? -v : v;
	}
	if (s->board.audio_out)
		s->board.audio_out(s->board.ctx, (int16_t)v);
}

// Make every sample that is due. Called before anything that changes what is played, and after every event.
static void audio_advance(hrc7000_t *s)
{
	hrc_audio_t *a = &s->audio;

	while (s->cpu.cycles >= a->next_sample) {
		audio_sample(s);
		a->next_sample += AUDIO_TICK;
	}
}

static void audio_lines(hrc7000_t *s)
{
	pic_set_line(s, SRC_PCM_WR, s->audio.pcm_wr);
	pic_set_line(s, SRC_PCM_RD, s->audio.pcm_rd);
}

// The 10 ms blocks of the two PCM buffers.
static void audio_blocks(hrc7000_t *s)
{
	hrc_audio_t *a = &s->audio;

	while (s->cpu.cycles >= a->mic_at) {
		int16_t blk[HRC_PCM_BLOCK] = { 0 };
		bool loud = false;
		if (s->board.mic_in)
			s->board.mic_in(s->board.ctx, blk, HRC_PCM_BLOCK);
		bool mute = s->mbuf[CODEC_BASE + CODEC_CR_ADC] & 0x80;
		for (unsigned i = 0; i < HRC_PCM_BLOCK; i++) {
			int16_t v = mute ? 0 : audio_gain(blk[i], s->mbuf[CODEC_BASE + CODEC_GCR_ADCL] & 0x3F);
			s->msram[PCM_MIC_OFF + 2 * i] = (uint8_t)v;
			s->msram[PCM_MIC_OFF + 2 * i + 1] = (uint8_t)((uint16_t)v >> 8);
			loud |= v != 0;
		}
		a->mic_blocks++;
		a->mic_loud_blocks += loud;
		a->pcm_wr = true;
		a->mic_at += PCM_PERIOD;
	}
	while (s->cpu.cycles >= a->spk_at) {
		for (unsigned i = 0; i < HRC_PCM_BLOCK; i++)
			a->spk[i] = (int16_t)(s->msram[PCM_SPK_OFF + 2 * i] | s->msram[PCM_SPK_OFF + 2 * i + 1] << 8);
		a->spk_left = HRC_PCM_BLOCK;
		a->spk_blocks++;
		a->pcm_rd = true;
		a->spk_at += PCM_PERIOD;
	}
	audio_lines(s);
}

static void audio_control_written(hrc7000_t *s, uint32_t old, uint32_t now)
{
	hrc_audio_t *a = &s->audio;

	if ((now & AUD_PCM_MIC) && !(old & AUD_PCM_MIC))
		a->mic_at = s->cpu.cycles + PCM_PERIOD;
	if (!(now & AUD_PCM_MIC))
		a->mic_at = UINT64_MAX;
	if ((now & AUD_PCM_SPK) && !(old & AUD_PCM_SPK))
		a->spk_at = s->cpu.cycles + PCM_PERIOD;
	if (!(now & AUD_PCM_SPK))
		a->spk_at = UINT64_MAX;
	if (!(now & AUD_RING_PLAY))
		a->ring_dry = false;
}

static void audio_irq_clear(hrc7000_t *s, uint32_t bits)
{
	if (bits & AUD_PCM_MIC)
		s->audio.pcm_wr = false;
	if (bits & AUD_PCM_SPK)
		s->audio.pcm_rd = false;
	audio_lines(s);
}

// After a reset the modem's audio is off and its FIFO empty. The sample clock runs on.
static void audio_reset(hrc7000_t *s)
{
	hrc_audio_t *a = &s->audio;

	a->ring_rd = a->ring_count = 0;
	a->ring_dry = false;
	a->mic_at = a->spk_at = UINT64_MAX;
	a->spk_left = 0;
	a->pcm_wr = a->pcm_rd = false;
	sys_set(s, AUDIO_CONTROL, 0x02);   // the one reset value the datasheet gives: I2S slave
}

// The modem's buffer page: storage, but for the prompt FIFO and the codec's registers.
static uint32_t mbuf_read(const hrc7000_t *s, uint32_t off, unsigned size)
{
	uint32_t v = 0;

	for (unsigned i = 0; i < size && off + i < HRC_MBUF_SIZE; i++)
		v |= (uint32_t)s->mbuf[off + i] << (8 * i);
	return v;
}

static void mbuf_write(hrc7000_t *s, uint32_t off, unsigned size, uint32_t v)
{
	hrc_audio_t *a = &s->audio;

	if (off - PROMPT_FIFO < PROMPT_PUSH) {
		audio_advance(s);
		a->ring_writes++;
		if (size != 1)
			a->ring_wide++;
		if (a->ring_count < HRC_PROMPT_RING) {
			a->ring[(a->ring_rd + a->ring_count) % HRC_PROMPT_RING] = (uint8_t)v;
			a->ring_count++;
		} else {
			a->ring_overflow++;
		}
	} else if (off - CODEC_BASE < CODEC_SIZE) {
		audio_advance(s);
	}
	for (unsigned i = 0; i < size && off + i < HRC_MBUF_SIZE; i++)
		s->mbuf[off + i] = (uint8_t)(v >> (8 * i));
}

uint32_t hrc_audio_control(const hrc7000_t *s)
{
	uint32_t v = sys_get(s, AUDIO_CONTROL) & ~AUD_RING_FULL;

	return s->audio.ring_count > HRC_PROMPT_RING / 2 ? v | AUD_RING_FULL : v;
}

void hrc_audio_line_out(const hrc7000_t *s, bool *enabled, bool *muted, int *gain_db)
{
	unsigned g = s->mbuf[CODEC_BASE + CODEC_GCR_DACL] & 0x3F;

	*enabled = sys_get(s, LINEOUT_CTRL) & 1;
	*muted = s->mbuf[CODEC_BASE + CODEC_CR_DAC] & 0x80;
	*gain_db = g < 32 ? -(int)g : 64 - (int)g;
}

static uint32_t dev_read(hrc7000_t *s, uint32_t addr, unsigned size)
{
	uint32_t page = addr & 0xFFFFF000u, off = addr & 0xFFF;

	switch (page) {
	case TIMER_BASE: if (off < 0x14 * HRC_NTIMERS) return timer_read(s, off); break;
	case WDT_BASE: return wdt_read(s, off);
	case GPIOA_BASE: return gpio_read(s, 0, off);
	case GPIOB_BASE: return gpio_read(s, 1, off);
	case GPIOC_BASE: return gpio_read(s, 2, off);
	case UART0_BASE: return uart_read(s, 0, off);
	case UART1_BASE: return uart_read(s, 1, off);
	case SSI_BASE: return ssi_read(s, 0, off);
	case PSSI_BASE: return ssi_read(s, 1, off);
	case SPI3_BASE: return ssi_read(s, 2, off);
	case I2C2_BASE: return i2c_read(s, off);
	case HRC_SYS_BASE: return sys_read(s, off, size);
	case HRC_MBUF_BASE: return mbuf_read(s, off, size);
	case PWM_BASE: return off / 4 < 16 ? s->pwm_reg[off / 4] : 0;
	case ADC_BASE: return off / 4 < 0x20 ? s->adc_reg[off / 4] : 0;
	case DAC_BASE: return off / 4 < 8 ? s->dac_reg[off / 4] : 0;
	case LCDC_BASE:
		if (off == 0x10) return s->lcdc_cfg;
		if (off == 0x28) return s->lcdc_en | ((s->lcdc_en & 1) ? 2 : 0);   // ready as soon as it is enabled
		return 0;
	case PIC_BASE:
		switch (off) {
		case 0x00: return s->pic_mode[0];
		case 0x60: return s->pic_mode[1];
		case 0x04: return s->pic_po[0];
		case 0x64: return s->pic_po[1];
		case 0x08: return (uint32_t)s->pic_mask;
		case 0x68: return (uint32_t)(s->pic_mask >> 32);
		case 0x44: return (uint32_t)s->pic_pending;
		case 0x48: return (uint32_t)(s->pic_pending >> 32);
		}
		return 0;
	case CACHE_BASE: return off / 4 < 4 ? s->cache_reg[off / 4] : 0;
	}
	if (addr - HRC_FLASH_BASE < HRC_FLASH_SIZE) {
		// Program flash while the controller cannot serve it (xip_ok): what the CPU would get is not known.
		s->xip_while_off++;
		return 0;
	}
	unmapped(s, addr, size, false, 0);
	return 0;
}

static uint32_t bus_read(void *ctx, uint32_t addr, unsigned size)
{
	hrc7000_t *s = ctx;
	uint32_t v = dev_read(s, addr, size);

	if (s->mmio_hook)
		s->mmio_hook(s->mmio_ctx, addr, size, false, v);
	return v;
}

static void bus_write(void *ctx, uint32_t addr, unsigned size, uint32_t v)
{
	hrc7000_t *s = ctx;
	uint32_t page = addr & 0xFFFFF000u, off = addr & 0xFFF;

	if (s->mmio_hook)
		s->mmio_hook(s->mmio_ctx, addr, size, true, v);

	switch (page) {
	case TIMER_BASE: if (off < 0x14 * HRC_NTIMERS) { timer_write(s, off, v); return; } break;
	case WDT_BASE: wdt_write(s, off, v); return;
	case GPIOA_BASE: gpio_write(s, 0, off, v); return;
	case GPIOB_BASE: gpio_write(s, 1, off, v); return;
	case GPIOC_BASE: gpio_write(s, 2, off, v); return;
	case UART0_BASE: uart_write(s, 0, off, v); return;
	case UART1_BASE: uart_write(s, 1, off, v); return;
	case SSI_BASE: ssi_write(s, 0, off, v); return;
	case PSSI_BASE: ssi_write(s, 1, off, v); return;
	case SPI3_BASE: ssi_write(s, 2, off, v); return;
	case I2C2_BASE: i2c_write(s, off, v); return;
	case HRC_SYS_BASE: sys_write(s, off, size, v); return;
	case HRC_MBUF_BASE: mbuf_write(s, off, size, v); return;
	case PWM_BASE: if (off / 4 < 16) s->pwm_reg[off / 4] = v; return;
	case ADC_BASE: adc_write(s, off, v); return;
	case DAC_BASE: if (off / 4 < 8) s->dac_reg[off / 4] = v; return;
	case LCDC_BASE:
		if (off == 0x00 || off == 0x04) {
			if (s->board.lcd_write)
				s->board.lcd_write(s->board.ctx, off == 0x04, (uint8_t)v);
		} else if (off == 0x10) {
			s->lcdc_cfg = v;
		} else if (off == 0x28) {
			s->lcdc_en = v;
		}
		return;
	case PIC_BASE:
		switch (off) {
		case 0x00: s->pic_mode[0] = v; break;
		case 0x60: s->pic_mode[1] = v; break;
		case 0x04: s->pic_po[0] = v; break;
		case 0x64: s->pic_po[1] = v; break;
		case 0x08: s->pic_mask = (s->pic_mask & ~0xFFFFFFFFull) | v; break;
		case 0x68: s->pic_mask = (s->pic_mask & 0xFFFFFFFFull) | (uint64_t)v << 32; break;
		case 0x10: s->pic_eoi_writes++; break;
		case 0x44: s->pic_pending &= ~(uint64_t)v; break;
		case 0x48: s->pic_pending &= ~((uint64_t)v << 32); break;
		}
		pic_update(s);
		return;
	case CACHE_BASE: if (off / 4 < 4) s->cache_reg[off / 4] = v; return;
	}
	// A write to program flash lands here too (the region is read-only); so does everything nothing answers.
	unmapped(s, addr, size, true, v);
}

// ---- Modeled stages -------------------------------------------------------------------------------------------
// The boot ROM and the radio's loader are not executed: their code is not available to this project. Each is a
// model of what it does on the pins. While one has the chip the CPU stands still and time passes from event to
// event; the stage uses UART0 as its code would, at the UART's own rate.

static void stage_pump(hrc7000_t *s)
{
	while (s->stage_tx_pos < s->stage_tx_len && uart_send(s, 0, s->stage_tx[s->stage_tx_pos]))
		s->stage_tx_pos++;
	if (s->stage_tx_pos == s->stage_tx_len)
		s->stage_tx_pos = s->stage_tx_len = 0;
}

size_t hrc_stage_rx(hrc7000_t *s, uint8_t *buf, size_t max)
{
	hrc_uart_t *u = &s->uart[0];
	size_t n = 0;

	while (n < max && u->rx_count) {
		// A flagged character (a break from a held PTT key, a framing error) is not data. Assumed: the boot
		// ROM and the loader pass over it; the spec does not say.
		if (!u->rx_flag[u->rx_head])
			buf[n++] = u->rx[u->rx_head];
		u->rx_head = (u->rx_head + 1) % HRC_UART_FIFO;
		u->rx_count--;
	}
	return n;
}

void hrc_stage_tx(hrc7000_t *s, const uint8_t *data, size_t len)
{
	if (s->stage_tx_len + len > s->stage_tx_cap) {
		size_t cap = (s->stage_tx_len + len) * 2 + 64;
		uint8_t *p = realloc(s->stage_tx, cap);
		if (!p)
			return;
		s->stage_tx = p;
		s->stage_tx_cap = cap;
	}
	memcpy(s->stage_tx + s->stage_tx_len, data, len);
	s->stage_tx_len += len;
	stage_pump(s);
}

bool hrc_stage_tx_idle(const hrc7000_t *s)
{
	return s->stage_tx_pos == s->stage_tx_len && s->uart[0].tx_level == 0;
}

void hrc_stage_wake(hrc7000_t *s, uint64_t cycle)
{
	if (cycle < s->stage_wake)
		s->stage_wake = cycle;
}

// UART0 as a stage sets it: 8 data bits, FIFOs on, no interrupts, the divisor nearest to `baud` on the APB clock.
static void stage_uart(hrc7000_t *s, uint32_t baud)
{
	hrc_uart_t *u = &s->uart[0];
	uint32_t div = (apb_hz(s) + 8 * baud) / (16 * baud);

	u->lcr = 0x03;
	u->fcr = 0x01;
	u->ier = 0;
	u->dll = (uint8_t)div;
	u->dlh = (uint8_t)(div >> 8);
}

static void start_cpu(hrc7000_t *s, uint32_t pc)
{
	s->stage = HRC_STAGE_CPU;
	s->stage_wake = UINT64_MAX;
	s->cpu.pc = pc;
}

void hrc_loader_handover(hrc7000_t *s)
{
	// hardware-dm32.md 1.1 and RadioFoundry's clock.c: the radio's loader starts the application on the 168 MHz PLL
	// with the APB at half of it, and with the flash controller in the mode it has after a reset.
	sys_set(s, CLK_MGR_PLL, 1u << 18 | 28u << 6 | 2u << 3 | 2u);
	sys_set(s, CLK_MGR_DIV, 0x2);
	sys_set(s, CLK_MGR_CTRL, 0x3);
	s->pll_lock_at = 0;
	sys_set(s, QUAD_ENABLE, 0);
	sys_set(s, LCSFC_BAUDR, 4);
	clock_update(s);
	stage_uart(s, 115200);
}

// ---- Boot ROM -------------------------------------------------------------------------------------------------
// The serial loader in the chip's ROM, from the measurements in hardware-dm32.md 13.3 and the frames RadioFoundry's
// stubtool.py sends: a frame is 02, a command, the sum of the payload, 03, then the payload.
//   after a reset   one 00 byte and the greeting 02 24 00 03, once; bytes that came before it are dropped
//   the window      the answer 02 14 00 03 must arrive within about 48 ms; otherwise the ROM sends the four bytes
//                   at flash offset 4 (the address it starts, 00 10 00 03 on this radio) and starts the firmware
//   18              address (4 bytes, big endian), 00 00 00 40, 256 bytes: written to memory, acknowledged 02 05 00 03
//   1B              address (4 bytes, big endian): acknowledged, then the program at the address runs
//   a bad sum, a second answer, anything else: 02 0A 00 03
// Assumed: the ROM talks at 115200 baud on whatever clock the chip has; the second word of command 18 is the
// length in 32-bit words; an acknowledgement leaves 4 ms after a block's last byte and 1 ms after a short frame
// (the measured 28 to 40 ms holds 23 ms on the wire and the cable's own delay); a byte that is not the start
// of a frame is passed over; flash without the flag at offset 0 leaves the chip doing nothing; the program
// starts in supervisor mode with interrupts off and every register 0.

enum { ROM_BOOTING, ROM_WINDOW, ROM_LOAD, ROM_STARTING, ROM_DARK };

static const uint8_t ROM_FLAG[4] = { 0x74, 0x68, 0x64, 0x0C };

static void rom_begin(hrc7000_t *s, int cause)
{
	hrc_rom_t *r = &s->rom;

	s->stage = HRC_STAGE_ROM;
	stage_uart(s, 115200);
	r->state = ROM_BOOTING;
	r->len = 0;
	r->reply_due = r->start_due = false;
	memset(r->buf, 0, sizeof r->buf);
	r->at = s->cpu.cycles + hrc_ms_to_cycles(cause == HRC_RESET_POWER_ON ? s->rom_greet_ms : s->rom_warm_ms);
}

static void rom_reply(hrc7000_t *s, uint8_t code, unsigned after_ms)
{
	hrc_rom_t *r = &s->rom;

	r->reply[0] = 0x02;
	r->reply[1] = code;
	r->reply[2] = 0x00;
	r->reply[3] = 0x03;
	r->reply_due = true;
	r->at = s->cpu.cycles + hrc_ms_to_cycles(after_ms);
	if (code == 0x0A)
		r->naks++;
}

// The window is over: the ROM starts what program flash names, if it can read it.
static void rom_give_up(hrc7000_t *s)
{
	hrc_rom_t *r = &s->rom;
	const uint8_t *f = s->flash;

	r->at = UINT64_MAX;
	if (!xip_ok(s) || memcmp(f, ROM_FLAG, 4)) {
		r->no_flag++;
		r->state = ROM_DARK;
		return;
	}
	r->gave_up++;
	hrc_stage_tx(s, f + 4, 4);
	uint32_t entry = f[4] | (uint32_t)f[5] << 8 | (uint32_t)f[6] << 16 | (uint32_t)f[7] << 24;
	if (s->loader_modeled && s->board.loader) {
		s->stage = HRC_STAGE_LOADER;
		entry = s->entry;
		if (!s->board.loader(s->board.ctx, true, &entry))
			start_cpu(s, entry);
	} else {
		start_cpu(s, entry);
	}
}

static void rom_frame(hrc7000_t *s)
{
	hrc_rom_t *r = &s->rom;
	const uint8_t *pl = r->buf + 4;
	unsigned n = r->len - 4, sum = 0;

	for (unsigned i = 0; i < n; i++)
		sum += pl[i];
	if ((sum & 0xFF) != r->buf[2]) {
		rom_reply(s, 0x0A, 1);
		return;
	}
	uint32_t addr = (uint32_t)pl[0] << 24 | (uint32_t)pl[1] << 16 | (uint32_t)pl[2] << 8 | pl[3];
	if (r->buf[1] == 0x18) {
		uint32_t words = (uint32_t)pl[4] << 24 | (uint32_t)pl[5] << 16 | (uint32_t)pl[6] << 8 | pl[7];
		uint32_t len = words * 4 < HRC_ROM_BLOCK ? words * 4 : HRC_ROM_BLOCK;
		if (addr - HRC_RAM_BASE < HRC_RAM_SIZE && HRC_RAM_SIZE - (addr - HRC_RAM_BASE) >= len)
			memcpy(s->ram + (addr - HRC_RAM_BASE), pl + 8, len);
		else
			r->bad_address++;   // what the ROM does with an address outside RAM is not known: nothing is written
		r->blocks++;
		rom_reply(s, 0x05, 4);
	} else if (r->buf[1] == 0x1B) {
		r->start_addr = addr;
		r->start_due = true;
		r->starts++;
		rom_reply(s, 0x05, 1);
	} else {
		rom_reply(s, 0x0A, 1);
	}
}

static void rom_step(hrc7000_t *s)
{
	hrc_rom_t *r = &s->rom;
	uint64_t now = s->cpu.cycles;
	uint8_t b;

	switch (r->state) {
	case ROM_BOOTING:
		while (hrc_stage_rx(s, &b, 1))
			r->dropped++;
		if (now >= r->at) {
			static const uint8_t greeting[5] = { 0x00, 0x02, 0x24, 0x00, 0x03 };
			hrc_stage_tx(s, greeting, sizeof greeting);
			r->greetings++;
			r->state = ROM_WINDOW;
			r->at = now + 5 * uart_byte_cycles(s, &s->uart[0]) + hrc_ms_to_cycles(s->rom_window_ms);
		}
		break;
	case ROM_WINDOW:
		while (r->state == ROM_WINDOW && hrc_stage_rx(s, &b, 1)) {
			memmove(r->buf, r->buf + 1, 3);
			r->buf[3] = b;
			if (r->buf[0] == 0x02 && r->buf[1] == 0x14 && r->buf[2] == 0x00 && r->buf[3] == 0x03) {
				r->answers++;
				r->state = ROM_LOAD;
				r->len = 0;
				r->at = UINT64_MAX;
			}
		}
		if (r->state == ROM_WINDOW && now >= r->at)
			rom_give_up(s);
		break;
	case ROM_LOAD:
		if (r->reply_due) {
			if (now < r->at)
				break;   // busy with the last frame: what arrives waits in the UART
			hrc_stage_tx(s, r->reply, 4);
			r->reply_due = false;
			r->at = UINT64_MAX;
			if (r->start_due) {
				r->state = ROM_STARTING;
				break;
			}
		}
		while (!r->reply_due && hrc_stage_rx(s, &b, 1)) {
			if (r->len == 0 && b != 0x02) {
				r->stray++;
				continue;
			}
			r->buf[r->len++] = b;
			if (r->len < 4)
				continue;
			if (r->buf[3] != 0x03) {   // not a frame after all: look for the next start
				r->stray++;
				r->len = 0;
				rom_reply(s, 0x0A, 1);
				break;
			}
			unsigned payload = r->buf[1] == 0x18 ? 8 + HRC_ROM_BLOCK : r->buf[1] == 0x1B ? 4 : 0;
			if (r->len == 4 + payload) {
				rom_frame(s);
				r->len = 0;
			}
		}
		break;
	case ROM_STARTING:
		if (hrc_stage_tx_idle(s))
			start_cpu(s, r->start_addr);
		break;
	}
}

// ---- Run ------------------------------------------------------------------------------------------------------

static uint64_t next_event(const hrc7000_t *s)
{
	uint64_t next = wdt_expiry(s), t;

	for (unsigned n = 0; n < HRC_NTIMERS; n++) {
		t = timer_next(s, n);
		if (t < next)
			next = t;
	}
	if (s->stage != HRC_STAGE_CPU) {
		if (s->stage_wake < next)
			next = s->stage_wake;
		if (s->stage == HRC_STAGE_ROM && s->rom.at < next)
			next = s->rom.at;
	}
	if (s->audio.mic_at < next)
		next = s->audio.mic_at;
	if (s->audio.spk_at < next)
		next = s->audio.spk_at;
	t = uart_next(s);
	return t < next ? t : next;
}

// A device changed: the CPU must come back no later than the next event.
static void resched(hrc7000_t *s)
{
	uint64_t next = next_event(s);

	s->cpu.deadline = next < s->run_target ? next : s->run_target;
}

static void process_events(hrc7000_t *s)
{
	for (unsigned n = 0; n < HRC_NTIMERS; n++)
		timer_advance(s, n);
	timer_lines(s);
	uart_advance(s);
	audio_advance(s);
	audio_blocks(s);
	if (s->stage == HRC_STAGE_OFF) {
		s->uart[0].rx_head = s->uart[0].rx_count = 0;   // nobody is listening
		s->uart[1].rx_head = s->uart[1].rx_count = 0;
	} else if (s->stage == HRC_STAGE_ROM) {
		rom_step(s);
	} else if (s->stage == HRC_STAGE_LOADER) {
		uint32_t entry = s->entry;
		s->stage_wake = UINT64_MAX;
		if (!s->board.loader(s->board.ctx, false, &entry))
			start_cpu(s, entry);
	}
	stage_pump(s);
	if (s->cpu.cycles >= wdt_expiry(s))
		s->reset_pending = true;
}

void hrc_run(hrc7000_t *s, uint64_t cycle)
{
	s->run_target = cycle;
	while (s->cpu.cycles < cycle && !s->stopped) {
		resched(s);
		if (s->stage != HRC_STAGE_CPU) {
			// A modeled stage has the chip: no instruction runs, time passes to the next event.
			if (s->cpu.cycles < s->cpu.deadline)
				s->cpu.cycles = s->cpu.deadline;
		} else {
			ck_stop_t why = ck_run(&s->cpu);
			if (why == CK_STOP_HALTED) {
				// Asleep until an interrupt: time passes to the next event.
				if (s->cpu.cycles < s->cpu.deadline)
					s->cpu.cycles = s->cpu.deadline;
			} else if (why == CK_STOP_EXCEPTION) {
				snprintf(s->stop_why, sizeof s->stop_why, "CPU exception %u at pc 0x%08x", s->cpu.stop_vector,
				         (unsigned)s->cpu.pc);
				s->stopped = true;
			}
		}
		process_events(s);
		if (s->reset_pending || s->soft_reset_pending) {
			int cause = s->soft_reset_pending ? HRC_RESET_SOFT : HRC_RESET_WATCHDOG;
			if (s->stop_on_reset) {
				snprintf(s->stop_why, sizeof s->stop_why, "%s reset at %.6f s, pc 0x%08x",
				         cause == HRC_RESET_SOFT ? "soft" : "watchdog", hrc_seconds(s), (unsigned)s->cpu.pc);
				s->stopped = true;
			}
			hrc_reset(s, cause);
		}
	}
}

// Every register to the value a reset of this cause leaves.
static void chip_clear(hrc7000_t *s, int cause)
{
	ck_cpu_t *c = &s->cpu;

	if (s->mbuf)
		audio_advance(s);   // what was due before the reset was played as things were
	memset(c->r, 0, sizeof c->r);
	// Assumed: whatever starts a program (the ROM, the radio's loader) leaves supervisor mode with interrupts
	// off and a vector base of 0.
	ck_set_psr(c, CK_PSR_S);
	c->vbr = c->epsr = c->epc = c->fpsr = c->fpc = 0;
	c->pc = s->entry;
	c->halted = false;
	c->irq_line = false;
	c->stop_request = false;

	s->pic_line = s->pic_pending = 0;
	s->pic_mask = ~0ull;
	memset(s->pic_mode, 0, sizeof s->pic_mode);
	memset(s->pic_po, 0, sizeof s->pic_po);
	memset(s->timer, 0, sizeof s->timer);
	s->wdt_unlocked = false;
	if (cause == HRC_RESET_WATCHDOG) {
		// A watchdog reset keeps the enable and both loads, and the counter starts again from the load.
		s->wdt_count = s->wdt_load;
		s->wdt_start_cycle = c->cycles;
	} else {
		// A soft reset turns the watchdog off (hardware-dm32.md 1.1). Assumed: the loads go back too.
		s->wdt_en = false;
		s->wdt_load = s->wdt_count = 0x7C0000000ull;   // the registers' reset values
		s->wdt_rst_load = 0x03F80000u;
	}
	memset(s->gpio, 0, sizeof s->gpio);
	for (unsigned p = 0; p < 2; p++) {
		hrc_uart_t *u = &s->uart[p];
		u->ier = u->fcr = u->lcr = u->mcr = u->dll = u->dlh = 0;
		u->rx_head = u->rx_count = u->tx_level = 0;
		u->lsr_err = 0;
		u->thre_latch = false;
		u->r_state = R_IDLE;                 // the receiver starts over; the line and its history are not the chip's
		u->r_from = s->cpu.cycles;
		u->r_wait = UINT64_MAX;
		uart_hunt(s, u, s->cpu.cycles);
	}
	s->stage_tx_pos = s->stage_tx_len = 0;
	s->stage_wake = UINT64_MAX;
	for (unsigned n = 0; n < 3; n++) {
		ssi_select(s, n, false);
		memset(&s->ssi[n].reg, 0, sizeof s->ssi[n].reg);
		s->ssi[n].tx_head = s->ssi[n].tx_count = s->ssi[n].rx_head = s->ssi[n].rx_count = 0;
		s->ssi[n].rx_left = 0;
	}
	// The I2C master is reset with the chip, its counts of what happened are kept. The clock on it is not
	// reset: it has its own supply.
	s->i2c2.con = s->i2c2.tar = s->i2c2.intr_mask = s->i2c2.hcnt = s->i2c2.lcnt = s->i2c2.rx_tl = s->i2c2.tx_tl = 0;
	s->i2c2.enable = s->i2c2.start = false;
	s->i2c2.tx_count = s->i2c2.rx_head = s->i2c2.rx_count = 0;
	s->lcdc_cfg = s->lcdc_en = 0;
	memset(s->adc_reg, 0, sizeof s->adc_reg);
	memset(s->dac_reg, 0, sizeof s->dac_reg);
	memset(s->pwm_reg, 0, sizeof s->pwm_reg);
	memset(s->cache_reg, 0, sizeof s->cache_reg);

	// System registers. After a reset the chip runs on the oscillator, the flash controller is in single-bit
	// mode at divider 4, and the CPU's and the system's reset bits read as released. A soft reset keeps the
	// clock manager and the flash controller's divider (hardware-dm32.md 1.1; RadioFoundry's system.c).
	// Assumed: it keeps the controller's quad mode word too (the documented soft reset clears that word first),
	// and a watchdog reset clears everything as a power-on does.
	uint8_t clk[0x2C];
	uint32_t baudr = sys_get(s, LCSFC_BAUDR), quad = sys_get(s, QUAD_ENABLE);
	memcpy(clk, s->sys + CLK_MGR_CTRL, sizeof clk);
	memset(s->sys, 0, HRC_SYS_SIZE);
	sys_set(s, SYS_SOFT_RSTN, RSTN_RUN);
	if (cause == HRC_RESET_SOFT) {
		memcpy(s->sys + CLK_MGR_CTRL, clk, sizeof clk);
		sys_set(s, LCSFC_BAUDR, baudr);
		sys_set(s, QUAD_ENABLE, quad);
	} else {
		sys_set(s, CLK_MGR_CTRL, 0x0C);
		sys_set(s, LCSFC_BAUDR, 4);
		s->pll_lock_at = UINT64_MAX;
	}
	clock_update(s);

	memset(s->mbuf, 0, HRC_MBUF_SIZE);
	audio_reset(s);
	audio_lines(s);
	if (cause == HRC_RESET_POWER_ON) {
		memset(s->ram, 0, HRC_RAM_SIZE);
		memset(s->msram, 0, HRC_MSRAM_SIZE);
	}
	if (s->board.gpio_out) {
		for (unsigned bank = 0; bank < 3; bank++)
			s->board.gpio_out(s->board.ctx, bank, 0, 0);
	}
	for (unsigned bank = 0; bank < 3; bank++)
		s->gpio[bank].last_ext = gpio_ext(s, bank);
	s->reset_pending = s->soft_reset_pending = false;
	s->rom.at = UINT64_MAX;
}

void hrc_reset(hrc7000_t *s, int cause)
{
	s->resets[cause]++;
	chip_clear(s, cause);
	if (s->boot_mode == HRC_BOOT_ROM) {
		rom_begin(s, cause);
	} else {
		hrc_loader_handover(s);
		start_cpu(s, s->entry);
	}
}

void hrc_power_off(hrc7000_t *s)
{
	if (s->stage == HRC_STAGE_OFF)
		return;
	chip_clear(s, HRC_RESET_POWER_ON);
	s->cpu.pc = 0;
	s->stage = HRC_STAGE_OFF;
	s->power_offs++;
}

bool hrc_init(hrc7000_t *s, const hrc_board_t *board)
{
	memset(s, 0, sizeof *s);
	s->audio.mic_at = s->audio.spk_at = UINT64_MAX;
	s->board = *board;
	if (!ck_init(&s->cpu))
		return false;
	s->flash = malloc(HRC_FLASH_SIZE);
	s->ram = calloc(1, HRC_RAM_SIZE);
	s->sys = calloc(1, HRC_SYS_SIZE);
	s->mbuf = calloc(1, HRC_MBUF_SIZE);
	s->msram = calloc(1, HRC_MSRAM_SIZE);
	if (!s->flash || !s->ram || !s->sys || !s->mbuf || !s->msram)
		return false;
	memset(s->flash, 0xFF, HRC_FLASH_SIZE);
	ck_add_region(&s->cpu, HRC_RAM_BASE, HRC_RAM_SIZE, s->ram, true, "ram");
	s->flash_region = &s->cpu.region[s->cpu.nregions];
	ck_add_region(&s->cpu, HRC_FLASH_BASE, HRC_FLASH_SIZE, s->flash, false, "program flash");
	ck_add_region(&s->cpu, HRC_MSRAM_BASE, HRC_MSRAM_SIZE, s->msram, true, "modem sram");
	// The modem's buffer page is not a plain region: the prompt FIFO and the codec's registers live in it.
	s->cpu.bus_ctx = s;
	s->cpu.bus_read = bus_read;
	s->cpu.bus_write = bus_write;
	s->cpu.irq_ack = pic_ack;
	s->insn_cycles = 2;
	s->entry = HRC_FLASH_BASE;
	s->boot_mode = HRC_BOOT_APP;
	s->stage = HRC_STAGE_OFF;
	s->cpu_div = 1;
	s->apb_div = 2;
	s->stage_wake = UINT64_MAX;
	s->loader_modeled = true;
	s->rom_greet_ms = 600;
	s->rom_warm_ms = 600;
	s->rom_window_ms = 48;
	s->loader_ms = 50;
	s->rom.at = UINT64_MAX;
	return true;
}

void hrc_free(hrc7000_t *s)
{
	ck_free(&s->cpu);
	free(s->flash);
	free(s->ram);
	free(s->sys);
	free(s->mbuf);
	free(s->msram);
	free(s->uart[0].in);
	free(s->uart[1].in);
	free(s->stage_tx);
}

bool hrc_load_program(hrc7000_t *s, uint32_t addr, const uint8_t *data, size_t len, uint32_t entry)
{
	if (addr < HRC_FLASH_BASE || addr - HRC_FLASH_BASE > HRC_FLASH_SIZE || len > HRC_FLASH_SIZE - (addr - HRC_FLASH_BASE))
		return false;
	memcpy(s->flash + (addr - HRC_FLASH_BASE), data, len);
	s->entry = entry;
	return true;
}
