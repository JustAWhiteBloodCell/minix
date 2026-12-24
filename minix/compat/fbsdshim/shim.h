/* The FreeBSD shim (docs/freebsd-compat.md). */
#ifndef FBSDSHIM_H
#define FBSDSHIM_H

#include <sys/types.h>
#include <stdint.h>
#include <minix/ipc.h>

/* The registers of a FreeBSD system call, as entry.S saves them. A handler
 * sets 'result' (and 'result2' for a second result, which goes to %rdx) and
 * returns 0, or returns a FreeBSD errno value. As on FreeBSD, %rdx keeps its
 * value if the call has no second result.
 */
struct shim_frame {
	uint64_t result;	/* %rax at the return */
	uint64_t nr;		/* the call number */
	uint64_t rdi, rsi, rdx, r10, r8, r9;	/* the arguments */
	uint64_t usp;		/* the stack pointer of the program */
	uint64_t result2;	/* the second result */
};

typedef int (*shim_handler_t)(struct shim_frame *f);

/* FreeBSD errno values that the shim itself returns. */
#define FBSD_ENOSYS	78

/* entry.S */
int shim_ipc_sendrec(endpoint_t endpoint, message *msg);

/* errno.c */
int fbsd_errno(int minix_errno);

/* lib.c */
void *memset(void *s, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
int shim_call(endpoint_t who, int type, message *m, uint64_t *result);
void shim_abort(const char *why) __dead;

#endif /* !FBSDSHIM_H */
