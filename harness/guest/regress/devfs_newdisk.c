/*
 * devfs_newdisk: /dev lists the partitions of a disk that a running driver
 * gets, without a lookup of their names.
 *
 * devfs probed the drives of a disk driver only when the driver started,
 * and again only on a lookup of a name that was not there. A drive or a
 * medium that came later (a hot-plugged SATA disk on AHCI, a file that
 * vnconfig(8) attaches to vnd) did not show in a listing of /dev. Root
 * cause: no event told devfs that the drives of a running driver changed.
 * The fix: a disk driver calls blockdriver_changed(), which publishes the
 * DS key "disk.LABEL", and devfs probes the drives of the driver again.
 *
 * The check makes a file with an MBR of two partitions, attaches it to
 * vnd0 with vnconfig(8), and reads /dev with readdir(3) only, until it
 * lists vnd0s1 and vnd0s2 (at most LIMIT_S seconds).
 */
#include <sys/types.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define IMAGE		"/tmp/devfs_newdisk.img"
#define SECTORS		16384		/* 8 MB */
#define LIMIT_S		5

static void
put_part(unsigned char *e, unsigned int start, unsigned int size)
{
	e[4] = 0x81;				/* MINIX */
	e[8] = start; e[9] = start >> 8; e[10] = start >> 16;
	e[11] = start >> 24;
	e[12] = size; e[13] = size >> 8; e[14] = size >> 16;
	e[15] = size >> 24;
}

static int
make_image(void)
{
	unsigned char mbr[512];
	int fd;

	memset(mbr, 0, sizeof(mbr));
	put_part(&mbr[446], 2048, 8192);
	put_part(&mbr[462], 10240, 4096);
	mbr[510] = 0x55;
	mbr[511] = 0xaa;
	if ((fd = open(IMAGE, O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0 ||
	    write(fd, mbr, sizeof(mbr)) != sizeof(mbr) ||
	    ftruncate(fd, (off_t)SECTORS * 512) != 0) {
		perror(IMAGE);
		return -1;
	}
	close(fd);
	return 0;
}

/* Return a bit mask: 1 if /dev lists vnd0s1, 2 if it lists vnd0s2. */
static int
listed(void)
{
	struct dirent *d;
	DIR *dir;
	int found = 0;

	if ((dir = opendir("/dev")) == NULL)
		return 0;
	while ((d = readdir(dir)) != NULL) {
		if (!strcmp(d->d_name, "vnd0s1"))
			found |= 1;
		if (!strcmp(d->d_name, "vnd0s2"))
			found |= 2;
	}
	closedir(dir);
	return found;
}

int
main(void)
{
	int i, found = 0;

	alarm(60);
	(void)system("vnconfig -u vnd0 2>/dev/null");
	if (make_image() != 0)
		return 1;
	if (system("vnconfig vnd0 " IMAGE) != 0) {
		printf("FAIL: vnconfig vnd0 failed\n");
		return 1;
	}
	for (i = 0; i < LIMIT_S * 10 && (found = listed()) != 3; i++)
		usleep(100000);
	(void)system("vnconfig -u vnd0");
	unlink(IMAGE);
	if (found != 3) {
		printf("FAIL: after vnconfig, /dev does not list%s%s in %d s "
		    "(devfs did not probe the new disk)\n",
		    (found & 1) ? "" : " vnd0s1", (found & 2) ? "" : " vnd0s2",
		    LIMIT_S);
		return 1;
	}
	printf("devfs new disk: ok (vnd0s1 and vnd0s2 after %d ms)\n",
	    i * 100);
	return 0;
}
