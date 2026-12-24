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
