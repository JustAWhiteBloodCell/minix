/* Small functions of the FreeBSD shim, which has no C library. */
#include "shim.h"

#include <minix/callnr.h>
#include <minix/com.h>

void *
memset(void *s, int c, size_t n)
{
	unsigned char *p = s;

	while (n-- > 0)
		*p++ = (unsigned char) c;
	return s;
}

void *
memcpy(void *dst, const void *src, size_t n)
{
	unsigned char *d = dst;
	const unsigned char *sp = src;

	while (n-- > 0)
		*d++ = *sp++;
	return dst;
}

size_t
strlen(const char *s)
{
	size_t n = 0;

	while (s[n] != '\0')
		n++;
	return n;
}

int
strncmp(const char *a, const char *b, size_t n)
{
	for (; n > 0; a++, b++, n--) {
		if (*a != *b)
			return (unsigned char) *a - (unsigned char) *b;
		if (*a == '\0')
			break;
	}
	return 0;
}

char *
strcpy(char *dst, const char *src)
{
	char *d = dst;

	while ((*d++ = *src++) != '\0')
		;
	return dst;
}

/* Send the MINIX call 'type' in 'm' to 'who' and wait for the reply. Return
 * 0 and set *result to the reply value, or return a FreeBSD errno value.
 */
int
shim_call(endpoint_t who, int type, message *m, uint64_t *result)
{
	int r;

	m->m_type = type;
	if ((r = shim_ipc_sendrec(who, m)) != 0)
		return fbsd_errno(r < 0 ? -r : r);
	if (m->m_type < 0)
		return fbsd_errno(-m->m_type);
	*result = (uint64_t) (int64_t) m->m_type;
	return 0;
}

/* End the process after an error in the shim itself. */
void
shim_abort(const char *why)
{
	static const char prefix[] = "fbsdshim: ";
	message m;
	uint64_t res;
	size_t len;

	for (len = 0; why[len] != '\0'; len++)
		;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readwrite.fd = 2;
	m.m_lc_vfs_readwrite.buf = (vir_bytes) prefix;
	m.m_lc_vfs_readwrite.len = sizeof(prefix) - 1;
	(void) shim_call(VFS_PROC_NR, VFS_WRITE, &m, &res);
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readwrite.fd = 2;
	m.m_lc_vfs_readwrite.buf = (vir_bytes) why;
	m.m_lc_vfs_readwrite.len = len;
	(void) shim_call(VFS_PROC_NR, VFS_WRITE, &m, &res);

	for (;;) {
		memset(&m, 0, sizeof(m));
		m.m_lc_pm_exit.status = 127;
		(void) shim_call(PM_PROC_NR, PM_EXIT, &m, &res);
	}
}

static void
shim_write2(const char *buf, size_t len)
{
	message m;
	uint64_t res;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readwrite.fd = 2;
	m.m_lc_vfs_readwrite.buf = (vir_bytes) buf;
	m.m_lc_vfs_readwrite.len = len;
	(void) shim_call(VFS_PROC_NR, VFS_WRITE, &m, &res);
}

/* Tell on the standard error output that the program made the system call
 * 'nr', which has no handler. Each number is told once.
 */
void
shim_log_nosys(uint64_t nr)
{
	static uint8_t told[1024 / 8];
	char buf[48] = "fbsdshim: no system call ";
	size_t len = 25;
	char digits[20];
	int n = 0;

	if (nr < 1024) {
		if (told[nr / 8] & (1 << (nr % 8)))
			return;
		told[nr / 8] |= 1 << (nr % 8);
	}
	do {
		digits[n++] = '0' + nr % 10;
		nr /= 10;
	} while (nr != 0 && n < (int) sizeof(digits));
	while (n > 0)
		buf[len++] = digits[--n];
	buf[len++] = '\n';
	shim_write2(buf, len);
}

#ifdef SHIM_TRACE
int shim_tls_set;
static size_t
put_hex(char *buf, uint64_t v)
{
	static const char hex[] = "0123456789abcdef";
	size_t n = 0;
	int shift;

	for (shift = 60; shift > 0 && ((v >> shift) & 0xf) == 0; shift -= 4)
		;
	for (; shift >= 0; shift -= 4)
		buf[n++] = hex[(v >> shift) & 0xf];
	return n;
}

/* With SHIM_TRACE: write each system call and its first arguments. */
void
shim_log_call(const struct shim_frame *f)
{
	char buf[128];
	size_t len = 0;
	uint64_t self = 0;
	unsigned int i;

	/* The thread: the TCB address at %fs:0, after the TLS is set. */
	if (shim_tls_set)
		__asm__ volatile("movq %%fs:0, %0" : "=r"(self));
	const uint64_t args[] = { (uint64_t) shim_trace_pid(), self, f->nr,
	    f->rdi, f->rsi, f->rdx };

	memcpy(buf, "[shim ", 6);
	len = 6;
	for (i = 0; i < 6; i++) {
		len += put_hex(buf + len, args[i]);
		buf[len++] = i == 5 ? ']' : ' ';
	}
	buf[len++] = '\n';
	shim_write2(buf, len);
}

/* The process ID for the trace. A child of fork clears it. */
pid_t shim_trace_pid_cache;

pid_t
shim_trace_pid(void)
{
	message m;
	uint64_t pid;

	if (shim_trace_pid_cache == 0) {
		memset(&m, 0, sizeof(m));
		if (shim_call(PM_PROC_NR, PM_GETPID, &m, &pid) == 0)
			shim_trace_pid_cache = (pid_t) pid;
	}
	return shim_trace_pid_cache;
}

/* Write a record of the run-time linker (SHIM_TRACE). */
void
shim_log_utrace(int event, uint64_t addr, const char *name)
{
	char buf[1100];
	size_t len = 8, n = 0;

	while (n < 1024 && name[n] != '\0')
		n++;

	memcpy(buf, "[utrace ", 8);
	len += put_hex(buf + len, (uint64_t) event);
	buf[len++] = ' ';
	len += put_hex(buf + len, addr);
	buf[len++] = ' ';
	memcpy(buf + len, name, n);
	len += n;
	buf[len++] = ']';
	buf[len++] = '\n';
	shim_write2(buf, len);
}

/* Write the path of a path call (SHIM_TRACE). */
void
shim_log_path(const char *path)
{
	char buf[1032];
	size_t len = strlen(path);

	if (len > sizeof(buf) - 8)
		len = sizeof(buf) - 8;
	memcpy(buf, "[path ", 6);
	memcpy(buf + 6, path, len);
	buf[6 + len] = ']';
	buf[7 + len] = '\n';
	shim_write2(buf, len + 8);
}

void
shim_log_result(const struct shim_frame *f, int r)
{
	char buf[64];
	size_t len;

	memcpy(buf, "[ret ", 5);
	len = 5;
	len += put_hex(buf + len, (uint64_t) shim_trace_pid());
	buf[len++] = ' ';
	len += put_hex(buf + len, f->nr);
	buf[len++] = ' ';
	len += put_hex(buf + len, r != 0 ? (uint64_t) r : f->result);
	buf[len++] = r != 0 ? 'E' : ']';
	buf[len++] = '\n';
	shim_write2(buf, len);
}
#endif
