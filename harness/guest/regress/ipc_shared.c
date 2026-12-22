/*
 * Check that messages and copies of processes on several CPUs, which the
 * kernel handles at the same time, go to the correct process.
 *
 * With the IPC fast path (boot option ipc_fast=1), the kernel runs message
 * hand-offs and copies between processes on all CPUs at the same time, in
 * shared mode of the big kernel lock (docs/ipc-without-bkl.md). Kernel state
 * that two CPUs change at the same time then gives a process the reply or the
 * data of a different process, or loses a message. Such state was, for
 * example, a static variable for the addresses of a copy.
 *
 * Each of PROCS processes has its own file: its size, its position and its
 * data are different from those of the other files. The checks, each with all
 * processes at the same time:
 *   reply  the results of lseek and fstat are those of the file of the
 *          process.
 *   data   pread gives the data of the file of the process.
 *   fault  pread into memory that has no pages yet, and into pages that the
 *          process shares with its parent after fork. The kernel must stop
 *          the copy, let VM handle the page fault, and do the copy again. The
 *          memory of the parent must not change.
 * A process that does not get its reply does not end: the time limit ends it.
 *
 * Usage: ipc_shared
 */
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PROCS		8
#define CALLS		20000
#define DATA_CALLS	5000
#define FAULT_ROUNDS	300
#define TIME_LIMIT	60	/* seconds for one check */
#define BLOCK		4096
#define BLOCKS		4
#define PARENT_BYTE	0x5a

static int fds[PROCS];
static struct stat stats[PROCS];
static unsigned char shared[BLOCKS * BLOCK] __aligned(BLOCK);
static int failures;

static unsigned char
file_byte(int proc)
{
	return 'A' + proc;
}

/* Tell if the first 'size' bytes of 'buf' all have the value 'byte'. */
static int
all_bytes(const unsigned char *buf, size_t size, unsigned char byte)
{
	size_t i;

	for (i = 0; i < size; i++)
		if (buf[i] != byte)
			return 0;
	return 1;
}

static const char *
check_reply(int proc)
{
	struct stat sb;
	off_t pos;
	int i;

	for (i = 0; i < CALLS; i++) {
		pos = (off_t)i * PROCS + proc;
		if (lseek(fds[proc], pos, SEEK_SET) != pos)
			return "lseek gave the position of a different call";
		if (fstat(fds[proc], &sb) != 0)
			return "fstat failed";
		if (sb.st_ino != stats[proc].st_ino ||
		    sb.st_size != stats[proc].st_size)
			return "fstat gave the data of a different file";
	}
	return NULL;
}

static const char *
check_data(int proc)
{
	unsigned char buf[512];
	int i;

	for (i = 0; i < DATA_CALLS; i++) {
		memset(buf, 0, sizeof(buf));
		if (pread(fds[proc], buf, sizeof(buf),
		    (i % BLOCKS) * BLOCK) != sizeof(buf))
			return "pread failed";
		if (!all_bytes(buf, sizeof(buf), file_byte(proc)))
			return "pread gave the data of a different file";
	}
	return NULL;
}

static const char *
check_fault(int proc)
{
	unsigned char *p;
	int i;

	if (pread(fds[proc], shared, sizeof(shared), 0) != sizeof(shared))
		return "pread into pages of the parent failed";
	if (!all_bytes(shared, sizeof(shared), file_byte(proc)))
		return "incorrect data in pages of the parent";
	for (i = 0; i < FAULT_ROUNDS; i++) {
		p = mmap(NULL, sizeof(shared), PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE, -1, 0);
		if (p == MAP_FAILED)
			return "mmap failed";
		if (pread(fds[proc], p, sizeof(shared), 0) != sizeof(shared))
			return "pread into new memory failed";
		if (!all_bytes(p, sizeof(shared), file_byte(proc)))
			return "incorrect data in new memory";
		munmap(p, sizeof(shared));
	}
	return NULL;
}

/* Run 'func' in PROCS processes at the same time. */
static void
run(const char *check, const char *(*func)(int))
{
	const char *text;
	int i, status;

	fflush(stdout);
	for (i = 0; i < PROCS; i++) {
		switch (fork()) {
		case -1:
			err(1, "fork");
		case 0:
			alarm(TIME_LIMIT);
			if ((text = func(i)) != NULL) {
				printf("FAIL: %s: process %d: %s\n", check, i,
				    text);
				fflush(stdout);
				_exit(1);
			}
			_exit(0);
		}
	}
	for (i = 0; i < PROCS; i++) {
		if (wait(&status) < 0)
			err(1, "wait");
		if (status != 0) {
			printf("FAIL: %s: a process ended with status 0x%x\n",
			    check, status);
			failures++;
		}
	}
}

static void
make_file(int proc)
{
	char path[] = "/tmp/ipc_shared.XXXXXX";
	unsigned char buf[BLOCK];
	int i;

	if ((fds[proc] = mkstemp(path)) < 0)
		err(1, "mkstemp");
	unlink(path);
	memset(buf, file_byte(proc), sizeof(buf));
	for (i = 0; i < BLOCKS; i++)
		if (write(fds[proc], buf, sizeof(buf)) != sizeof(buf))
			err(1, "write");
	if (write(fds[proc], buf, proc + 1) != proc + 1)
		err(1, "write");
	if (fstat(fds[proc], &stats[proc]) != 0)
		err(1, "fstat");
}

int
main(void)
{
	int i;

	for (i = 0; i < PROCS; i++)
		make_file(i);
	memset(shared, PARENT_BYTE, sizeof(shared));

	run("reply", check_reply);
	run("data", check_data);
	run("fault", check_fault);
	if (!all_bytes(shared, sizeof(shared), PARENT_BYTE)) {
		printf("FAIL: fault: a copy changed the memory of the parent\n");
		failures++;
	}
	if (failures == 0)
		printf("ok: reply, data, fault with %d processes\n", PROCS);
	return failures != 0;
}
