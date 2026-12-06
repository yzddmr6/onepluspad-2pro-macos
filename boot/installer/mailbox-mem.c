/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Read or zero a single 4 KiB physical page via /dev/mem mmap().
 *
 * ARM64 Linux drivers/char/mem.c rejects read()/write() on no-map
 * reserved-memory carveouts (such as cvp@9cb00000) with -EFAULT, while
 * mmap() maps them via remap_pfn_range(). Byte-wise volatile accesses
 * avoid DC ZVA and unaligned faults on uncached/device mappings.
 *
 * Compiled freestanding with no libc dependency, like reboot-bootloader.S.
 */
#include <stddef.h>
#include <stdint.h>

#define PAGE_BYTES 4096U

/* Linux asm-generic / aarch64 syscall numbers and ABI constants. */
#define SYS_openat     56L
#define SYS_close      57L
#define SYS_write      64L
#define SYS_exit_group 94L
#define SYS_munmap     215L
#define SYS_mmap       222L

#define AT_FDCWD   (-100L)
#define O_RDONLY   0L
#define O_RDWR     2L
#define O_SYNC     0x101000L
#define PROT_READ  1L
#define PROT_WRITE 2L
#define MAP_SHARED 1L
#define EINTR      4L

static long sys6(long nr, long a0, long a1, long a2, long a3, long a4, long a5)
{
	register long x8 __asm__("x8") = nr;
	register long x0 __asm__("x0") = a0;
	register long x1 __asm__("x1") = a1;
	register long x2 __asm__("x2") = a2;
	register long x3 __asm__("x3") = a3;
	register long x4 __asm__("x4") = a4;
	register long x5 __asm__("x5") = a5;

	__asm__ volatile("svc #0"
			 : "+r"(x0)
			 : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
			 : "memory");
	return x0;
}

static __attribute__((noreturn)) void die(int code)
{
	sys6(SYS_exit_group, code, 0, 0, 0, 0, 0);
	__builtin_unreachable();
}

static int streq(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

static int parse_addr(const char *s, uint64_t *out)
{
	uint64_t base = 10, val = 0;

	if (!s || !*s)
		return -1;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		base = 16;
		s += 2;
		if (!*s)
			return -1;
	}
	while (*s) {
		uint64_t d;
		if (*s >= '0' && *s <= '9')
			d = (uint64_t)(*s - '0');
		else if (base == 16 && *s >= 'a' && *s <= 'f')
			d = (uint64_t)(*s - 'a' + 10);
		else if (base == 16 && *s >= 'A' && *s <= 'F')
			d = (uint64_t)(*s - 'A' + 10);
		else
			return -1;
		if (val > (UINT64_MAX - d) / base)
			return -1;
		val = val * base + d;
		s++;
	}
	if ((val & (PAGE_BYTES - 1U)) != 0)
		return -1;
	*out = val;
	return 0;
}

static int write_all(int fd, const uint8_t *buf, size_t len)
{
	while (len > 0) {
		long n = sys6(SYS_write, fd, (long)buf, (long)len, 0, 0, 0);
		if (n < 0) {
			if (n == -EINTR)
				continue;
			return -1;
		}
		buf += (size_t)n;
		len -= (size_t)n;
	}
	return 0;
}

static int run_main(int argc, char **argv)
{
	int is_clear;
	uint64_t addr = 0;
	long fd, map, prot, flags;
	volatile uint8_t *p;
	uint8_t buf[PAGE_BYTES];
	size_t i;

	if (argc != 3)
		return 2;
	if (streq(argv[1], "clear"))
		is_clear = 1;
	else if (streq(argv[1], "read"))
		is_clear = 0;
	else
		return 2;
	if (parse_addr(argv[2], &addr) != 0)
		return 2;

	flags = (is_clear ? O_RDWR : O_RDONLY) | O_SYNC;
	prot = is_clear ? (PROT_READ | PROT_WRITE) : PROT_READ;

	fd = sys6(SYS_openat, AT_FDCWD, (long)"/dev/mem", flags, 0, 0, 0);
	if (fd < 0)
		return 1;
	map = sys6(SYS_mmap, 0, PAGE_BYTES, prot, MAP_SHARED, fd, (long)addr);
	if (map < 0 && map >= -4095) {
		sys6(SYS_close, fd, 0, 0, 0, 0, 0);
		return 1;
	}

	p = (volatile uint8_t *)(uintptr_t)map;
	if (is_clear) {
		for (i = 0; i < PAGE_BYTES; i++)
			p[i] = 0;
		__asm__ volatile("dsb sy" ::: "memory");
	} else {
		for (i = 0; i < PAGE_BYTES; i++)
			buf[i] = p[i];
		if (write_all(1, buf, PAGE_BYTES) != 0) {
			sys6(SYS_munmap, map, PAGE_BYTES, 0, 0, 0, 0);
			sys6(SYS_close, fd, 0, 0, 0, 0, 0);
			return 1;
		}
	}

	sys6(SYS_munmap, map, PAGE_BYTES, 0, 0, 0, 0);
	sys6(SYS_close, fd, 0, 0, 0, 0, 0);
	return 0;
}

__attribute__((used)) static void start_c(long *sp)
{
	int argc = (int)sp[0];
	char **argv = (char **)&sp[1];

	die(run_main(argc, argv));
}

__attribute__((naked)) void _start(void)
{
	__asm__ volatile(
		"mov x0, sp\n"
		"b start_c\n"
	);
}
