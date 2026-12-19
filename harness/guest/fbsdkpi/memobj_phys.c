/*
 * The checks of the pages of memory objects that a driver sets, with the
 * test driver memobj_phys_drv.c on /dev/mobjphys: page 0 of the mapping is
 * a RAM page of the driver (MEMOBJ_LINK), and page 1 is the register page
 * of the edu device (MEMOBJ_SETPHYS).
 *   - The process reads the text of the driver on page 0, and the driver
 *     reads what the process writes (the same physical page).
 *   - The process reads the identification register of edu (0x010000ed)
 *     on page 1, and the liveness register gives the inverse of the value
 *     that the process writes (device memory, not a copy).
 *   - After munmap(2), a second mapping gives the same pages.
 * The program writes a "FAIL:" line for each failure and exits with 1 if
 * a check fails.
 */
#include <sys/mman.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define DEV	"/dev/mobjphys"
#define PAGE	4096

static int failures;

static void
check(int fd, int round)
{
	volatile uint32_t *reg;
	char buf[64];
	char *p;

	p = mmap(NULL, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED) {
		printf("FAIL: round %d: mmap: %s\n", round, strerror(errno));
		failures++;
		return;
	}
	if (round == 1 && strcmp(p, "ram page of the driver") != 0) {
		printf("FAIL: page 0 has \"%.30s\"\n", p);
		failures++;
	}
	if (round == 2 && strcmp(p, "written by the process") != 0) {
		printf("FAIL: round 2: page 0 has \"%.30s\"\n", p);
		failures++;
	}
	strcpy(p, "written by the process");
	memset(buf, 0, sizeof(buf));
	if (pread(fd, buf, sizeof(buf) - 1, 0) < 0 ||
	    strcmp(buf, "written by the process") != 0) {
		printf("FAIL: round %d: the driver reads \"%.30s\"\n", round,
		    buf);
		failures++;
	}

	reg = (volatile uint32_t *)(p + PAGE);
	if (reg[0] != 0x010000ed) {
		printf("FAIL: round %d: the edu ident register is 0x%x\n",
		    round, reg[0]);
		failures++;
	}
	reg[1] = 0x12345678 + round;
	if (reg[1] != ~(uint32_t)(0x12345678 + round)) {
		printf("FAIL: round %d: the edu liveness register gives 0x%x\n",
		    round, reg[1]);
		failures++;
	}
	munmap(p, 2 * PAGE);
}

int
main(void)
{
	int fd;

	if ((fd = open(DEV, O_RDWR)) < 0) {
		printf("FAIL: open %s: %s\n", DEV, strerror(errno));
		return 1;
	}
	check(fd, 1);
	check(fd, 2);
	close(fd);
	if (failures == 0)
		printf("ok: RAM and device pages of a memory object\n");
	return failures != 0;
}
