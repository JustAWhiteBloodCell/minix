/*
 * A process can map more distinct files than OPEN_MAX at the same time.
 *
 * Root cause: VM keeps one VFS file descriptor for each distinct file that
 * is mapped (fdref.c of VM), for all processes together. The descriptor
 * table of VM in VFS had OPEN_MAX (255) entries, as the table of each
 * process. Thus mmap(2) of the next distinct file failed with EMFILE when
 * the system had approximately 250 distinct files mapped. A desktop
 * session maps more libraries than that.
 */
#include <sys/mman.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define NFILES	400
#define DIR	"/usr/tmp/mmap_many"

static int failures;

static void
fail(const char *what, int i)
{
	printf("FAIL: %s, file %d (errno %d)\n", what, i, errno);
	failures++;
}

int
main(void)
{
	static char *maps[NFILES];
	char path[64], buf[64];
	long pagesize = sysconf(_SC_PAGESIZE);
	int i, fd, mapped = 0;

	(void)mkdir(DIR, 0755);
	for (i = 0; i < NFILES; i++) {
		snprintf(path, sizeof(path), DIR "/f%d", i);
		if ((fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644)) < 0) {
			fail("open", i);
			break;
		}
		memset(buf, 0, sizeof(buf));
		snprintf(buf, sizeof(buf), "file %d", i);
		if (write(fd, buf, sizeof(buf)) != sizeof(buf) ||
		    ftruncate(fd, pagesize) != 0) {
			fail("write", i);
			close(fd);
			break;
		}
		maps[i] = mmap(NULL, pagesize, PROT_READ, MAP_PRIVATE, fd, 0);
		close(fd);
		if (maps[i] == MAP_FAILED) {
			maps[i] = NULL;
			fail("mmap", i);
			break;
		}
		mapped++;
	}

	for (i = 0; i < mapped; i++) {
		snprintf(buf, sizeof(buf), "file %d", i);
		if (strcmp(maps[i], buf) != 0)
			fail("contents of the mapping", i);
		munmap(maps[i], pagesize);
	}
	for (i = 0; i < NFILES; i++) {
		snprintf(path, sizeof(path), DIR "/f%d", i);
		(void)unlink(path);
	}
	(void)rmdir(DIR);

	if (mapped != NFILES)
		printf("FAIL: %d of %d files mapped\n", mapped, NFILES);
	if (failures == 0 && mapped == NFILES) {
		printf("ok: %d distinct files mapped\n", mapped);
		return 0;
	}
	return 1;
}
