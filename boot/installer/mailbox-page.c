// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * linux-sm8750 923afcd8b90b, mm/char-mem.c and arch/arm64/mm/{mmap,mmu}.c:
 * read_mem/write_mem require valid_phys_addr_range(), which excludes the
 * no-map CVP reservation. mmap checks the physical range separately and
 * maps this page uncached. Use the same O_SYNC mapping as boot-switch.
 */
#include "../stage0/handoff.h"

/* Linux arm64 takes the syscall number in x8 and returns the result in x0. */
#define SYSCALL(name, nr, args)						\
	extern long sys_##name args;					\
	__asm__(".text\nsys_" #name ":\nmov x8, #" #nr "\nsvc #0\nret\n")

SYSCALL(openat, 56, (int, const char *, int, unsigned int));
SYSCALL(close, 57, (int));
SYSCALL(write, 64, (int, const void *, unsigned long));
SYSCALL(munmap, 215, (void *, unsigned long));
SYSCALL(mmap, 222, (void *, unsigned long, int, int, int, unsigned long));

#define AT_FDCWD	(-100)
#define O_RDONLY	0
#define O_RDWR		2
#define O_SYNC		04010000
#define PROT_READ	1
#define PROT_WRITE	2
#define MAP_SHARED	1
#define EINTR		4
#define EIO		5

static int streq(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

static long write_all(int fd, const void *data, unsigned long left)
{
	const char *p = data;

	while (left) {
		long n = sys_write(fd, p, left);

		if (n == -EINTR)
			continue;
		if (n <= 0)
			return n ? n : -EIO;
		p += n;
		left -= n;
	}
	return 0;
}

static int report_errno(const char *message, unsigned long len, long result)
{
	char digits[3 * sizeof(unsigned int) + 1];
	char *end = digits + sizeof(digits);
	char *p = end;
	unsigned int err = -result;

	*--p = '\n';
	do {
		*--p = '0' + err % 10;
		err /= 10;
	} while (err);
	write_all(2, message, len);
	write_all(2, p, end - p);
	return 1;
}

#define fail(op, result) report_errno(op ": errno ", sizeof(op ": errno ") - 1, result)

int mailbox_main(long argc, char **argv)
{
	stage0_u32 buf[STAGE0_MAILBOX_BYTES / sizeof(stage0_u32)];
	volatile stage0_u32 *page;
	long fd, map, unmapped, closed, ret;
	int clear;

	if (argc != 2)
		return 2;
	clear = streq(argv[1], "clear");
	if (!clear && !streq(argv[1], "read"))
		return 2;

	fd = sys_openat(AT_FDCWD, "/dev/mem", O_SYNC | (clear ? O_RDWR : O_RDONLY), 0);
	if (fd < 0)
		return fail("open /dev/mem", fd);
	map = sys_mmap(0, sizeof(buf), PROT_READ | (clear ? PROT_WRITE : 0),
		       MAP_SHARED, fd, MAILBOX_BASE);
	if (map < 0) {
		sys_close(fd);
		return fail("mmap /dev/mem", map);
	}
	page = (volatile stage0_u32 *)map;
	if (clear) {
		for (unsigned int i = 0; i < sizeof(buf) / sizeof(buf[0]); i++)
			page[i] = 0;
		stage0_mb();
	} else {
		for (unsigned int i = 0; i < sizeof(buf) / sizeof(buf[0]); i++)
			buf[i] = page[i];
	}
	unmapped = sys_munmap((void *)map, sizeof(buf));
	closed = sys_close(fd);
	if (unmapped < 0)
		return fail("munmap /dev/mem", unmapped);
	if (closed < 0)
		return fail("close /dev/mem", closed);
	if (!clear) {
		ret = write_all(1, buf, sizeof(buf));
		if (ret < 0)
			return fail("write stdout", ret);
	}
	return 0;
}

__asm__(".text\n.global _start\n_start:\n"
	"ldr x0, [sp]\n"
	"add x1, sp, #8\n"
	"bl mailbox_main\n"
	"mov x8, #93\n"	/* exit */
	"svc #0\n");
