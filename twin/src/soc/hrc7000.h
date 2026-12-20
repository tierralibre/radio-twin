// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// HR_C7000 system-on-chip model: the CK803S core, its memories, and the peripherals a firmware image touches.
// Everything outside the chip (flash, display, keys, the RF chip) belongs to a board, which plugs in through
// hrc_board_t. Time is virtual: it advances with executed instructions only, so a run is repeatable.
//
// Source of every register described here: RadioFoundry's hardware description (docs/spec/hardware-dm32.md) and
// what its platform code does with the register. Where neither says how the hardware behaves, the comment at
// that place in hrc7000.c says "assumed" and gives the choice made.

#ifndef TWIN_HRC7000_H
#define TWIN_HRC7000_H

#include "ck_cpu.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HRC_CPU_HZ        168000000u   // virtual time counts cycles of this clock: the PLL output the firmware runs on
#define HRC_OSC_HZ        24000000u    // the crystal: the system clock after a chip reset, and the watchdog's clock
#define HRC_FLASH_BASE    0x03000000u  // program flash, execute in place
#define HRC_FLASH_SIZE    0x00100000u
#define HRC_RAM_BASE      0x00010000u
#define HRC_RAM_SIZE      0x00048000u
#define HRC_SYS_BASE      0x11000000u  // system, clock, pin mux and modem registers
#define HRC_SYS_SIZE      0x00001000u
#define HRC_MBUF_BASE     0x16000000u  // modem buffers, byte wide
#define HRC_MBUF_SIZE     0x00001000u
#define HRC_MSRAM_BASE    0x18000000u  // modem SRAM
#define HRC_MSRAM_SIZE    0x00008000u

#define HRC_UART_FIFO     16           // assumed depth of both FIFOs
#define HRC_NTIMERS       6
#define HRC_SSI_FIFO      32           // assumed depth of both FIFOs of an SPI master
#define HRC_ROM_BLOCK     256          // bytes in one block of the boot ROM's load command
#define HRC_AUDIO_HZ      8000u        // the modem's audio sample rate
#define HRC_PROMPT_RING   128          // the prompt FIFO in bytes: two halves of one 32-sample push
#define HRC_PCM_BLOCK     80           // samples in one 10 ms block of the microphone and speaker PCM buffers

enum { HRC_RESET_POWER_ON, HRC_RESET_WATCHDOG, HRC_RESET_SOFT, HRC_NRESETS };

// What a chip reset leads to.
enum {
	HRC_BOOT_APP,   // straight to the application, in the state the radio's own loader hands over
	HRC_BOOT_ROM,   // as on the radio: the boot ROM and its serial window, the loader, then the application
};

// Who has the chip. The boot ROM's code is not available and the vendor's loader may not be taken apart, so
// both are modeled by what they do on the pins; the CPU stands still while one of them has the chip.
enum { HRC_STAGE_OFF, HRC_STAGE_ROM, HRC_STAGE_LOADER, HRC_STAGE_CPU };   // OFF: the chip has no power

typedef struct {
	void *ctx;
	uint32_t (*gpio_in)(void *ctx, unsigned bank);                           // levels on the pins from outside
	void (*gpio_out)(void *ctx, unsigned bank, uint32_t dr, uint32_t ddr);   // after DR or DDR changed
	uint8_t (*spi0_xfer)(void *ctx, uint8_t out);                            // one byte each way on SPI0
	void (*lcd_write)(void *ctx, bool is_data, uint8_t value);               // LCD controller bus
	void (*uart_tx)(void *ctx, unsigned port, uint8_t value);                // a byte leaves UART0 or UART1
	uint32_t (*adc_read)(void *ctx, unsigned channel);                       // 10-bit conversion result
	// The program flash chip on the flash controller's own SPI port (chip select is the controller's).
	void (*pflash_select)(void *ctx, bool selected);
	uint8_t (*pflash_xfer)(void *ctx, uint8_t out);
	// The radio's own loader, modeled. Called with begin = true when the boot ROM starts the firmware, then
	// after every event for as long as it returns true (it keeps the chip). When it returns false the CPU
	// starts at *entry. It talks on UART0 through hrc_stage_rx / hrc_stage_tx.
	bool (*loader)(void *ctx, bool begin, uint32_t *entry);
	// Audio, one call for every sample (HRC_AUDIO_HZ): what the codec's line out carries.
	void (*audio_out)(void *ctx, int16_t line_out);
	// The newest n samples at the codec's microphone input, the oldest first.
	void (*mic_in)(void *ctx, int16_t *buf, unsigned n);
} hrc_board_t;

// The modem's audio side (hardware-dm32.md 9; modem-hrc7000.md 3 and 8.4): the prompt FIFO, the microphone and
// speaker PCM buffers it shares with the CPU, and the codec. A sample is made every 125 us of virtual time,
// from the moment the twin starts and whether or not the chip has power, so that a recording keeps time.
typedef struct {
	uint64_t next_sample;         // when the next sample is due
	uint64_t samples;             // samples made so far
	uint32_t fm_tone_phase;       // the FM transmitter's sub-audio tone; a full circle is 2^32
	uint8_t ring[HRC_PROMPT_RING];
	unsigned ring_rd, ring_count;
	bool ring_dry;                // play is on and the FIFO has run out
	uint64_t mic_at, spk_at;      // when the next 10 ms block of each PCM buffer is due
	int16_t spk[HRC_PCM_BLOCK];   // the speaker block being played
	unsigned spk_left;
	bool pcm_wr, pcm_rd;          // the two interrupt requests, until INTERP_CLEAR takes them
	uint64_t ring_writes, ring_wide, ring_overflow, ring_played, ring_ran_dry;
	uint64_t mic_blocks, spk_blocks, mic_loud_blocks;
	uint64_t out_loud;            // line out samples that were not silence
	int32_t out_peak;
} hrc_audio_t;

typedef struct {
	uint32_t load, ctrl;
	bool irq;             // interrupt status: set at zero, cleared by reading EOI or disabling
	bool zero_done;       // the current run down has already reached zero
	uint64_t start_apb;   // APB tick at which the counter held start_val
	uint32_t start_val;
} hrc_timer_t;

typedef struct {
	uint8_t ier, fcr, lcr, mcr, dll, dlh;
	uint8_t rx[HRC_UART_FIFO];
	uint8_t rx_flag[HRC_UART_FIFO];   // framing error (0x08) and break (0x10) of each character waiting
	unsigned rx_head, rx_count;
	uint8_t lsr_err;              // overrun, cleared by reading LSR
	uint64_t rx_last_cycle;       // when the newest byte arrived
	uint8_t *in;                  // bytes the host has still to send
	size_t in_len, in_pos, in_cap;
	// The receive line, bit by bit. The host's character on the wire now and the one before (start bit, eight
	// data bits low bit first, stop bit: bit n of *_bits is the level in bit time n), and whether something
	// else holds the line low (on the DM-32UV the PTT key shares UART0's line).
	bool w_valid, wp_valid;
	uint64_t w_start, w_bit, wp_start, wp_bit;
	uint16_t w_bits, wp_bits;
	uint64_t host_bit;            // cycles per bit the host sends at; 0 = the rate this UART is set to
	bool held_low;
	uint64_t held_since;          // when held_low last changed
	// The receiver: hunting for a start bit, inside a character, or after a break waiting for the line to rise
	uint8_t r_state;
	uint64_t r_from, r_start, r_bit, r_done, r_wait;
	uint64_t rx_flagged, rx_breaks, rx_masked;   // characters with a line error; breaks; host bytes sent into a held line
	unsigned tx_level;
	uint64_t tx_next_cycle;       // when the next byte has left
	bool thre_latch;              // "transmitter empty" interrupt, outside threshold mode
	uint64_t tx_bytes, rx_bytes, overruns;
} hrc_uart_t;

typedef struct {
	uint32_t dr, ddr, inten, intmask, inttype, polarity, bothedge, intstatus;
	uint32_t last_ext;
} hrc_gpio_t;

typedef struct {
	uint32_t addr, pc;
	uint8_t size;
	bool write;
	uint32_t value;
	uint64_t count;
} hrc_unmapped_t;

// An SPI master of the DesignWare kind: SPI0 (the data flash), the program flash controller's port, and SPI
// master 3, which reaches only the chip's eFuse.
typedef struct {
	uint32_t reg[0x20];
	uint8_t tx[HRC_SSI_FIFO], rx[HRC_SSI_FIFO];
	unsigned tx_head, tx_count, rx_head, rx_count;
	bool selected;           // the port's own chip select is active
	uint32_t rx_left;        // frames still to clock in (receive-only and read modes)
	uint64_t frames, rx_overflows, rx_waits;
} hrc_ssi_t;

// I2C master 2, inside the chip: only the real-time clock is on it (hardware-dm32.md 3.3).
#define HRC_I2C_FIFO 16
typedef struct {
	uint32_t con, tar, intr_mask, hcnt, lcnt, rx_tl, tx_tl;
	bool enable, start;
	bool first;              // the next byte written is the first of its transfer: the register's number
	uint16_t tx[HRC_I2C_FIFO];
	uint8_t rx[HRC_I2C_FIFO];
	unsigned tx_count, rx_head, rx_count;
	uint64_t transfers, bytes_written, bytes_read, no_device, tx_overflows, rx_overflows;
} hrc_i2c_t;

// The real-time clock. It has its own crystal and a coin cell: no reset of the chip touches it, and it keeps
// time while the radio is off.
typedef struct {
	uint8_t reg[0x20];       // the load registers, the control register, the valid flag; the rest as storage
	uint8_t pointer;         // the register the next byte goes to or comes from
	bool running;
	uint64_t base_seconds;   // its time at base_cycle, in seconds since day 0, 00:00:00
	uint64_t base_cycle;
	uint64_t loads, other_writes;
} hrc_rtc_t;

// The boot ROM's serial loader (hardware-dm32.md 13.3).
typedef struct {
	uint8_t state;
	uint64_t at;             // when the current state ends (greeting due, window over, acknowledgement due)
	uint8_t buf[4 + 8 + HRC_ROM_BLOCK];
	unsigned len;
	uint8_t reply[4];
	bool reply_due;
	uint32_t start_addr;     // set by the start command
	bool start_due;
	uint64_t greetings, answers, blocks, naks, starts, gave_up, dropped, stray, no_flag, bad_address;
} hrc_rom_t;

typedef struct hrc7000 {
	ck_cpu_t cpu;
	hrc_board_t board;
	uint32_t entry;               // the application's first instruction (where the radio's loader starts it)

	uint8_t *flash, *ram, *sys, *mbuf, *msram;

	// Boot
	int boot_mode;                // HRC_BOOT_*
	int stage;                    // HRC_STAGE_*
	bool loader_modeled;          // the ROM hands over to the board's loader model, not to code in program flash
	uint32_t rom_greet_ms;        // power-on to the ROM's greeting (measured: 600 to 2700)
	uint32_t rom_warm_ms;         // assumed: the same after a reset of a chip that already had power
	uint32_t rom_window_ms;       // how long the ROM waits for the answer (measured: about 48)
	uint32_t loader_ms;           // assumed: how long the radio's loader takes before it starts the application
	hrc_rom_t rom;
	uint8_t *stage_tx;            // bytes a modeled stage has still to send on UART0
	size_t stage_tx_len, stage_tx_pos, stage_tx_cap;
	uint64_t stage_wake;          // a modeled stage wants to run again no later than this

	// Clocks. Virtual time counts cycles of the 168 MHz PLL clock whatever the chip runs on.
	uint32_t insn_cycles;         // CPU clock cycles for one instruction
	uint32_t cpu_div;             // time units for one CPU clock cycle: 1 on the PLL, 7 on the oscillator
	uint32_t apb_div;             // time units for one tick of the APB clock (timers, UARTs)
	uint64_t apb_base_cycle, apb_base_tick;
	uint64_t pll_lock_at;         // when the PLL's lock flag rises
	uint64_t clock_changes, clock_unsupported, clock_switch_unlocked, clock_pll_rewrites;
	uint32_t pll_div;         // the CPU clock's divider at the PLL's last setting; 0: none yet
	bool clock_pll_blank;     // the chip runs from a PLL whose register holds no setting
	ck_region_t *flash_region;    // program flash as the CPU sees it: there only while execute in place works
	uint64_t xip_while_off;       // reads of program flash while the controller could not serve them
	uint64_t pflash_port_in_quad; // frames on the controller's SPI port while it was in quad mode

	// Interrupt controller: 64 sources, source s is vector s + 32
	uint64_t pic_line, pic_pending, pic_mask;
	uint32_t pic_mode[2], pic_po[2];
	uint64_t pic_eoi_writes, irqs_taken[64];

	hrc_timer_t timer[HRC_NTIMERS];

	// Watchdog: a 35-bit up-counter at 24 MHz; overflow resets the chip
	bool wdt_unlocked, wdt_en;
	uint64_t wdt_load;            // start value written to OT_LOAD_H/L
	uint64_t wdt_count;           // the counter's value at wdt_start_cycle: the load as it was at the last feed
	uint64_t wdt_start_cycle;
	uint32_t wdt_rst_load;
	uint64_t wdt_feeds;

	hrc_gpio_t gpio[3];
	hrc_uart_t uart[2];

	hrc_ssi_t ssi[3];             // 0: SPI0, the data flash. 1: the program flash controller's port. 2: SPI3
	uint8_t efuse[8];             // what SPI3 clocks in, one byte a frame, from the first at every chip select
	unsigned efuse_at;
	hrc_i2c_t i2c2;
	hrc_rtc_t rtc;

	hrc_audio_t audio;

	uint32_t lcdc_cfg, lcdc_en;
	uint32_t adc_reg[0x20], dac_reg[8], pwm_reg[16], cache_reg[4];

	// Run control
	uint64_t run_target;          // the cycle hrc_run stops at
	unsigned resets[HRC_NRESETS]; // by cause
	unsigned power_offs;
	bool stop_on_reset, reset_pending, soft_reset_pending;
	bool stopped;                 // set by a stop condition; cleared by the caller
	char stop_why[160];

	// Accesses to addresses no device answers at: reads give 0, writes are dropped
	hrc_unmapped_t unmapped[32];
	unsigned n_unmapped;
	uint64_t unmapped_total;

	// Every register access, for whoever wants to watch (a trace file). NULL: nobody.
	void (*mmio_hook)(void *ctx, uint32_t addr, unsigned size, bool write, uint32_t value);
	void *mmio_ctx;
} hrc7000_t;

bool hrc_init(hrc7000_t *s, const hrc_board_t *board);
// The modem's audio control register as the CPU would read it, and how the codec's line out is set.
uint32_t hrc_audio_control(const hrc7000_t *s);
void hrc_audio_line_out(const hrc7000_t *s, bool *enabled, bool *muted, int *gain_db);
void hrc_free(hrc7000_t *s);
// Copies an image into program flash. `entry` is the application's first instruction.
bool hrc_load_program(hrc7000_t *s, uint32_t addr, const uint8_t *data, size_t len, uint32_t entry);
void hrc_reset(hrc7000_t *s, int cause);
// The supply is gone: nothing runs and no pin is driven until hrc_reset(s, HRC_RESET_POWER_ON).
void hrc_power_off(hrc7000_t *s);
// For a modeled stage (the board's loader): bytes UART0 has received, and bytes to send at the UART's rate.
size_t hrc_stage_rx(hrc7000_t *s, uint8_t *buf, size_t max);
void hrc_stage_tx(hrc7000_t *s, const uint8_t *data, size_t len);
bool hrc_stage_tx_idle(const hrc7000_t *s);      // everything queued has left the pin
void hrc_stage_wake(hrc7000_t *s, uint64_t cycle);
// The clocks and the UART as the radio's loader leaves them (the PLL at 168 MHz, 115200 baud).
void hrc_loader_handover(hrc7000_t *s);
// Runs until the CPU clock has counted to `cycle`, or until a stop condition (then s->stopped is set).
void hrc_run(hrc7000_t *s, uint64_t cycle);
// Queues bytes for the receive pin of UART `port`; they arrive one byte time apart at the port's baud rate.
void hrc_uart_rx(hrc7000_t *s, unsigned port, const uint8_t *data, size_t len);
// Something outside the UART pulls its receive line low, or lets go of it (a key wired to the line).
void hrc_uart_line_hold(hrc7000_t *s, unsigned port, bool low);
// The level of the receive line now: low while it is held, and during every 0 bit the host sends.
bool hrc_uart_line_low(hrc7000_t *s, unsigned port);
// The host's bit rate for the bytes it sends from now on; 0 = whatever rate the UART is set to (the default).
void hrc_uart_host_baud(hrc7000_t *s, unsigned port, uint32_t baud);
// The board calls this after a level it supplies through gpio_in has changed (pin interrupts).
void hrc_gpio_changed(hrc7000_t *s);

// ---- The real-time clock (hardware-dm32.md 3.3) ----
// Its time now, in seconds since day 0, 00:00:00.
uint64_t hrc_rtc_seconds(const hrc7000_t *s);
// As if it had been set and started earlier (by a computer, at the factory): running, its time marked valid.
void hrc_rtc_set(hrc7000_t *s, uint64_t seconds);

// ---- The modem's FM transmitter (modem-hrc7000.md 8) ----
// It runs while FM_PTT is set in FM mode.
bool hrc_fm_tx_on(const hrc7000_t *s);
// The CTCSS tone it sends, in thousandths of a hertz (0: none), and that tone's deviation in hertz.
uint32_t hrc_fm_tx_ctcss_mhz(const hrc7000_t *s);
unsigned hrc_fm_tx_ctcss_dev_hz(const hrc7000_t *s);
// Whether it was asked for a DCS code, which this model does not send.
bool hrc_fm_tx_dcs(const hrc7000_t *s);
// The deviation its limiter holds the voice to, in hertz.
unsigned hrc_fm_tx_ceiling_hz(const hrc7000_t *s);
// One sample (8 kHz) of what it asks the carrier to do, in quarters of a hertz of deviation, from one sample of
// the sound at the codec's microphone input. 0 while it does not run.
int32_t hrc_fm_tx_sample(hrc7000_t *s, int16_t mic);

static inline uint64_t hrc_cycles(const hrc7000_t *s) { return s->cpu.cycles; }
static inline double hrc_seconds(const hrc7000_t *s) { return (double)s->cpu.cycles / HRC_CPU_HZ; }
static inline uint64_t hrc_ms_to_cycles(uint64_t ms) { return ms * (HRC_CPU_HZ / 1000u); }

#endif
