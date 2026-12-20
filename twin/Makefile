# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors

CC ?= cc
CFLAGS ?= -std=c99 -O2 -g -Wall -Wextra -Wpedantic -Werror
INC := -Isrc/cpu -Isrc/soc -Isrc/chips -Isrc/board -Isrc/host
CPU_SRC := src/cpu/ck_decode.c src/cpu/ck_exec.c src/cpu/ck_dis.c
RADIO_SRC := src/soc/hrc7000.c src/chips/spi_nor.c src/chips/st7789.c src/chips/fd6818.c src/chips/gps_nmea.c \
	src/chips/rda5807m.c src/board/dm32.c src/board/dm32_loader.c src/host/png.c
HDR := $(wildcard src/*/*.h)

all: build/twin-dis build/twin-run build/twin-dm32

build/twin-dis: tools/twin_dis.c $(CPU_SRC) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) $(INC) -o $@ tools/twin_dis.c $(CPU_SRC)

build/twin-run: tools/twin_run.c $(CPU_SRC) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) $(INC) -o $@ tools/twin_run.c $(CPU_SRC)

# _POSIX_C_SOURCE: clock_gettime and nanosleep, for the serial socket's pacing
build/twin-dm32: src/host/twin_dm32.c $(RADIO_SRC) $(CPU_SRC) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L -D_DARWIN_C_SOURCE $(INC) -o $@ src/host/twin_dm32.c $(RADIO_SRC) $(CPU_SRC)

# The checks. FW = an application image, LISTING = its objdump listing, RF = a RadioFoundry tree (for its debug tool),
# CROSS_BIN = the C-SKY compiler's bin directory.
PYTHON ?= python3
RF ?= ../radiofoundry
FW ?= $(RF)/build/dm32/rfoundry_dm32.bin
LISTING ?= $(RF)/build/dm32/rfoundry_dm32.dis
CROSS_BIN ?= ../toolchains/csky-elf/bin

check-cpu: all
	$(PYTHON) tools/v1_decoder_check.py $(LISTING)
	PATH=$(CROSS_BIN):$$PATH $(PYTHON) tools/v2_run.py --firmware-dis $(LISTING)

check-mutants: all
	PATH=$(CROSS_BIN):$$PATH $(PYTHON) tools/v2_run.py > build/v2_last.txt 2>&1
	$(PYTHON) tools/v2_mutate.py
	$(PYTHON) tools/chips_mutate.py --fw $(FW) --debug-tool $(RF)/tools/rfoundry_debug.py
	$(PYTHON) tools/rehearse_mutate.py --rf $(RF)
	$(PYTHON) tools/line_mutate.py --fw $(FW) --rf $(RF)
	$(PYTHON) tools/audio_mutate.py --fw $(FW) --rf $(RF)
	$(PYTHON) tools/rx_mutate.py --fw $(FW) --rf $(RF)
	$(PYTHON) tools/tx_mutate.py --fw $(FW) --rf $(RF)
	$(PYTHON) tools/rtc_mutate.py --fw $(FW) --rf $(RF)
	$(PYTHON) tools/panel_mutate.py --fw $(FW)

check-boot: all
	$(PYTHON) tools/boot_check.py --fw $(FW) --debug-tool $(RF)/tools/rfoundry_debug.py
	$(PYTHON) tools/line_check.py --fw $(FW) --rf $(RF)
	$(PYTHON) tools/audio_check.py --fw $(FW) --rf $(RF)
	$(PYTHON) tools/rx_check.py --fw $(FW) --rf $(RF)
	$(PYTHON) tools/tx_check.py --fw $(FW) --rf $(RF)
	$(PYTHON) tools/rtc_check.py --fw $(FW) --rf $(RF)

# The front panel, worked by a headless Chrome (CHROME names the browser's binary)
check-panel: all
	$(PYTHON) tools/panel_check.py --fw $(FW)

# RadioFoundry's own backup and install tools against the twin. They need pyserial: PYTHON=../.venv/bin/python
check-rehearse: all
	$(PYTHON) tools/rehearse.py --rf $(RF) --fw $(FW)

# Our own firmware's band scope against stations on the air (OURS is our firmware tree, built for the radio), and the
# defects planted in the twin's stations that the check must report
OURS ?= ../ours

# The twin in a browser: the WebAssembly build against twin-dm32, and the built page (../web/dist) in a headless
# Chrome. They need emcc and Node (the first) and Chrome (the second); WEB_FW is the image the page was built with
WEB_FW ?= $(OURS)/build/dm32/rfoundry_dm32.bin
check-web: all
	$(PYTHON) tools/web_check.py --fw $(WEB_FW)
	$(PYTHON) tools/web_page_check.py --fw $(WEB_FW)

check-web-mutants: all
	$(PYTHON) tools/web_mutate.py --fw $(WEB_FW)
	$(PYTHON) tools/web_page_mutate.py --fw $(WEB_FW)

check-scope: all
	$(PYTHON) tools/scope_check.py --fw $(OURS)/build/dm32/rfoundry_dm32.bin --rf $(OURS)

check-scope-mutants: all
	$(PYTHON) tools/scope_mutate.py --fw $(OURS)/build/dm32/rfoundry_dm32.bin --rf $(OURS)

check: check-cpu check-boot

clean:
	rm -rf build

.PHONY: check-scope check-scope-mutants all clean check check-cpu check-mutants check-boot check-rehearse check-panel check-web check-web-mutants
