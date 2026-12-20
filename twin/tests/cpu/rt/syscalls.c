// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// The C library's system calls for the CPU bench: output goes to the bench's character register, the heap
// grows from the end of .bss, and nothing else exists. This newlib calls them by their plain names.

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

#define BENCH_PUTC (*(volatile uint32_t *)0xF0000000u)
#define BENCH_EXIT (*(volatile uint32_t *)0xF0000004u)

extern char __heap_start[];
extern char __heap_end[];

int write(int fd, const char *buf, int len)
{
	(void)fd;
	for (int i = 0; i < len; i++)
		BENCH_PUTC = (uint8_t)buf[i];
	return len;
}

void *sbrk(ptrdiff_t incr)
{
	static char *brk = __heap_start;
	char *old = brk;

	if (brk + incr > __heap_end) {
		errno = ENOMEM;
		return (void *)-1;
	}
	brk += incr;
	return old;
}

void _exit(int status)
{
	BENCH_EXIT = (uint32_t)status;
	for (;;)
		;
}

int close(int fd) { (void)fd; return -1; }
int fstat(int fd, struct stat *st) { (void)fd; st->st_mode = S_IFCHR; return 0; }
int isatty(int fd) { (void)fd; return 1; }
int lseek(int fd, int off, int whence) { (void)fd; (void)off; (void)whence; return 0; }
int read(int fd, char *buf, int len) { (void)fd; (void)buf; (void)len; return 0; }
int kill(int pid, int sig) { (void)pid; (void)sig; errno = EINVAL; return -1; }
int getpid(void) { return 1; }
