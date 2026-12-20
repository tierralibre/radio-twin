// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// Disassembles instructions given one per line on standard input as "ADDRESS RAW", both hexadecimal. RAW has 4
// digits for a 16-bit instruction and 8 for a 32-bit one, first half-word first, as objdump prints them.
// Output: "ADDRESS RAW<TAB>mnemonic<TAB>operands". Used by v1_decoder_check.py.

#include "ck_cpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
	char line[256];

	while (fgets(line, sizeof line, stdin)) {
		char a[32], raw[32], mnem[16], ops[96];
		ck_insn_t d;

		if (sscanf(line, "%31s %31s", a, raw) != 2)
			continue;
		uint32_t addr = (uint32_t)strtoul(a, NULL, 16);
		uint32_t word = (uint32_t)strtoul(raw, NULL, 16);
		unsigned len = strlen(raw) == 4 ? 2 : 4;
		// A 4-byte item whose first half-word is not a 32-bit opcode is not one instruction.
		if (len == 4 && ck_insn_len((uint16_t)(word >> 16)) != 4) {
			printf("%s %s\tdata\t\n", a, raw);
			continue;
		}
		if (len == 2 && ck_insn_len((uint16_t)word) != 2) {
			printf("%s %s\tdata\t\n", a, raw);
			continue;
		}
		ck_decode(word, len, &d);
		ck_disasm(&d, addr, mnem, sizeof mnem, ops, sizeof ops);
		printf("%s %s\t%s\t%s\n", a, raw, mnem, ops);
	}
	return 0;
}
