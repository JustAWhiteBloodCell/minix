/*
 * sysctl of the FreeBSD shim: __sysctl and __sysctlbyname.
 *
 * The shim knows a fixed list of FreeBSD names. A name gives a fixed
 * value (the system is "FreeBSD" for FreeBSD programs), or a value from
 * the MIB service of MINIX, under a MINIX name of up to four numbers
 * without a 0. Names that the list does not have give
 * ENOENT. The names without a fixed number on FreeBSD (OID_AUTO) get
 * numbers from FBSD_OID_AUTO up, for sysctlnametomib(3).
 */
#include "shim.h"

#include <sys/sysctl.h>
#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/acpi.h>
#include <fcntl.h>

#define FBSD_OID_AUTO	0x100

#define FBSD_OSRELDATE		1500000
#define FBSD_OSRELEASE		"15.0-RELEASE"
#define FBSD_VERSION		"FreeBSD 15.0-RELEASE MINIX-CS"

enum kind { K_STR, K_INT, K_LONG, K_MIB, K_FUNC, K_BATT };

struct node {
	const char *name;
	int mib[4];
	unsigned int len;
	enum kind kind;
	const char *str;	/* K_STR */
	long val;		/* K_INT, K_LONG; K_BATT: the unit */
	int mmib[4];		/* K_MIB: the MINIX name, ends at a 0 */
	int (*func)(void *oldp, size_t *oldlenp);	/* K_FUNC */
};

static int pagesizes(void *oldp, size_t *oldlenp);
static int usrstack(void *oldp, size_t *oldlenp);
static int vm_guest(void *oldp, size_t *oldlenp);
static int availpages(void *oldp, size_t *oldlenp);

static const struct node nodes[] = {
	{ "kern.ostype", { 1, 1 }, 2, K_STR, "FreeBSD", 0, { 0 }, NULL },
	{ "kern.osrelease", { 1, 2 }, 2, K_STR, FBSD_OSRELEASE, 0, { 0 },
	    NULL },
	{ "kern.osrevision", { 1, 3 }, 2, K_INT, NULL, 199506, { 0 }, NULL },
	{ "kern.version", { 1, 4 }, 2, K_STR, FBSD_VERSION, 0, { 0 }, NULL },
	{ "kern.maxproc", { 1, 6 }, 2, K_MIB, NULL, 0, { 1, 6 }, NULL },
	{ "kern.maxfiles", { 1, 7 }, 2, K_MIB, NULL, 0, { 1, 7 }, NULL },
	{ "kern.argmax", { 1, 8 }, 2, K_MIB, NULL, 0, { 1, 8 }, NULL },
	{ "kern.hostname", { 1, 10 }, 2, K_MIB, NULL, 0, { 1, 10 }, NULL },
	{ "kern.ngroups", { 1, 18 }, 2, K_MIB, NULL, 0, { 1, 18 }, NULL },
	{ "kern.domainname", { 1, 22 }, 2, K_MIB, NULL, 0, { 1, 22 }, NULL },
	{ "kern.boottime", { 1, 21 }, 2, K_MIB, NULL, 0, { 1, 83 }, NULL },
	{ "kern.osreldate", { 1, 24 }, 2, K_INT, NULL, FBSD_OSRELDATE, { 0 },
	    NULL },
	{ "kern.usrstack", { 1, 33 }, 2, K_FUNC, NULL, 0, { 0 }, usrstack },
	{ "kern.iov_max", { 1, 35 }, 2, K_INT, NULL, 1024, { 0 }, NULL },
	/* PM gives process IDs below 30000 (NR_PIDS). */
	{ "kern.pid_max", { 1, FBSD_OID_AUTO + 3 }, 2, K_INT, NULL, 30000,
	    { 0 }, NULL },
	{ "hw.machine", { 6, 1 }, 2, K_STR, "amd64", 0, { 0 }, NULL },
	{ "hw.ncpu", { 6, 3 }, 2, K_MIB, NULL, 0, { 6, 3 }, NULL },
	{ "hw.pagesize", { 6, 7 }, 2, K_INT, NULL, 4096, { 0 }, NULL },
	{ "hw.machine_arch", { 6, 11 }, 2, K_STR, "amd64", 0, { 0 }, NULL },
	{ "hw.physmem", { 6, 5 }, 2, K_MIB, NULL, 0, { 6, 13 }, NULL },
	{ "hw.availpages", { 6, FBSD_OID_AUTO + 1 }, 2, K_FUNC, NULL, 0,
	    { 0 }, availpages },
	{ "user.cs_path", { 8, 1 }, 2, K_STR, "/usr/bin:/bin:/usr/sbin:/sbin",
	    0, { 0 }, NULL },
	{ "user.localbase", { 8, FBSD_OID_AUTO + 0 }, 2, K_STR, "/usr/local",
	    0, { 0 }, NULL },
	{ "vm.overcommit", { 2, FBSD_OID_AUTO + 0 }, 2, K_INT, NULL, 0,
	    { 0 }, NULL },
	{ "hw.pagesizes", { 6, FBSD_OID_AUTO + 0 }, 2, K_FUNC, NULL, 0,
	    { 0 }, pagesizes },
	{ "kern.smp.cpus", { 1, FBSD_OID_AUTO + 0, 1 }, 3, K_MIB, NULL, 0,
	    { 6, 3 }, NULL },
	{ "kern.smp.maxcpus", { 1, FBSD_OID_AUTO + 0, 2 }, 3, K_INT, NULL,
	    256, { 0 }, NULL },
	{ "kern.vm_guest", { 1, FBSD_OID_AUTO + 1 }, 2, K_FUNC, NULL, 0,
	    { 0 }, vm_guest },
	/* The ports that lwIP gives to sockets without a bound port. */
	{ "net.inet.ip.portrange.first", { 4, 2, 0, FBSD_OID_AUTO + 0 }, 4,
	    K_INT, NULL, 49152, { 0 }, NULL },
	{ "net.inet.ip.portrange.last", { 4, 2, 0, FBSD_OID_AUTO + 1 }, 4,
	    K_INT, NULL, 65535, { 0 }, NULL },
	/* The batteries and the AC adapter, from the ACPI service. */
	{ "hw.acpi.acline", { 6, FBSD_OID_AUTO + 2, FBSD_OID_AUTO + 0 }, 3,
	    K_MIB, NULL, 0, { CTL_HW, HW_ACPI, HW_ACPI_ACLINE }, NULL },
	{ "hw.acpi.battery.life", { 6, FBSD_OID_AUTO + 2, FBSD_OID_AUTO + 1,
	    FBSD_OID_AUTO + 0 }, 4, K_MIB, NULL, 0, { CTL_HW, HW_ACPI,
	    HW_ACPI_BATTERY, HW_ACPI_BATTERY_LIFE }, NULL },
	{ "hw.acpi.battery.time", { 6, FBSD_OID_AUTO + 2, FBSD_OID_AUTO + 1,
	    FBSD_OID_AUTO + 1 }, 4, K_MIB, NULL, 0, { CTL_HW, HW_ACPI,
	    HW_ACPI_BATTERY, HW_ACPI_BATTERY_TIME }, NULL },
	{ "hw.acpi.battery.state", { 6, FBSD_OID_AUTO + 2, FBSD_OID_AUTO + 1,
	    FBSD_OID_AUTO + 2 }, 4, K_MIB, NULL, 0, { CTL_HW, HW_ACPI,
	    HW_ACPI_BATTERY, HW_ACPI_BATTERY_STATE }, NULL },
	{ "hw.acpi.battery.units", { 6, FBSD_OID_AUTO + 2, FBSD_OID_AUTO + 1,
	    FBSD_OID_AUTO + 3 }, 4, K_MIB, NULL, 0, { CTL_HW, HW_ACPI,
	    HW_ACPI_BATTERY, HW_ACPI_BATTERY_UNITS }, NULL },
	{ "hw.acpi.battery.rate", { 6, FBSD_OID_AUTO + 2, FBSD_OID_AUTO + 1,
	    FBSD_OID_AUTO + 4 }, 4, K_MIB, NULL, 0, { CTL_HW, HW_ACPI,
	    HW_ACPI_BATTERY, HW_ACPI_BATTERY_RATE }, NULL },
	{ "hw.acpi.battery.info_expire", { 6, FBSD_OID_AUTO + 2,
	    FBSD_OID_AUTO + 1, FBSD_OID_AUTO + 5 }, 4, K_MIB, NULL, 0,
	    { CTL_HW, HW_ACPI, HW_ACPI_BATTERY, HW_ACPI_BATTERY_INFO_EXPIRE },
	    NULL },
	/* The battery devices of newbus: UPower finds the batteries with
	 * dev.battery.N.%driver and reads them with the ioctls of /dev/acpi.
	 */
	{ "dev.battery.0.%driver", { FBSD_OID_AUTO + 0, FBSD_OID_AUTO + 0, 0,
	    FBSD_OID_AUTO + 0 }, 4, K_BATT, NULL, 0, { 0 }, NULL },
	{ "dev.battery.1.%driver", { FBSD_OID_AUTO + 0, FBSD_OID_AUTO + 0, 1,
	    FBSD_OID_AUTO + 0 }, 4, K_BATT, NULL, 1, { 0 }, NULL },
	{ "dev.battery.2.%driver", { FBSD_OID_AUTO + 0, FBSD_OID_AUTO + 0, 2,
	    FBSD_OID_AUTO + 0 }, 4, K_BATT, NULL, 2, { 0 }, NULL },
	{ "dev.battery.3.%driver", { FBSD_OID_AUTO + 0, FBSD_OID_AUTO + 0, 3,
	    FBSD_OID_AUTO + 0 }, 4, K_BATT, NULL, 3, { 0 }, NULL },
	/* The size of cpuset_t (CPU_SETSIZE 1024) */
	{ "kern.sched.cpusetsize", { 1, FBSD_OID_AUTO + 2, 1 }, 3, K_INT,
	    NULL, 128, { 0 }, NULL },
};

#define NNODES	(sizeof(nodes) / sizeof(nodes[0]))

static int
pagesizes(void *oldp, size_t *oldlenp)
{
	static const long sizes[3] = { 4096, 2 * 1024 * 1024, 0 };
	size_t n = *oldlenp < sizeof(sizes) ? *oldlenp : sizeof(sizes);

	if (oldp != NULL)
		memcpy(oldp, sizes, n);
	*oldlenp = oldp != NULL ? n : sizeof(sizes);
	return 0;
}

static int
str_eq(const char *a, const char *b, size_t blen)
{
	size_t i;

	for (i = 0; i < blen; i++)
		if (a[i] != b[i] || a[i] == '\0')
			return 0;
	return a[blen] == '\0';
}

/* Copy the value 'val' of 'size' bytes to 'oldp' as sysctl(3) does: only
 * the size if 'oldp' is NULL, ENOMEM if the buffer is too small.
 */
int
sysctl_copy_out(const void *val, size_t size, void *oldp, size_t *oldlenp)
{
	if (oldp == NULL) {
		*oldlenp = size;
		return 0;
	}
	if (*oldlenp < size) {
		memcpy(oldp, val, *oldlenp);
		return FBSD_ENOMEM;
	}
	memcpy(oldp, val, size);
	*oldlenp = size;
	return 0;
}

/* kern.vm_guest: the hypervisor, from the CPUID instruction ("none" on
 * a real computer). Tests of FreeBSD use it to accept a less exact time.
 */
static int
vm_guest(void *oldp, size_t *oldlenp)
{
	uint32_t a, b, c, d;
	char vendor[13];
	const char *name = "none";

	__asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) :
	    "a"(1), "c"(0));
	if (c & (1U << 31)) {
		__asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c),
		    "=d"(d) : "a"(0x40000000), "c"(0));
		memcpy(vendor, &b, 4);
		memcpy(vendor + 4, &c, 4);
		memcpy(vendor + 8, &d, 4);
		vendor[12] = '\0';
		name = str_eq(vendor, "KVMKVMKVM", 9) ? "kvm" :
		    "generic";
	}
	return sysctl_copy_out(name, strlen(name) + 1, oldp, oldlenp);
}

/* kern.usrstack: the top of the stack of the main thread. */
static int
usrstack(void *oldp, size_t *oldlenp)
{
	unsigned long top = shim_kerninfo()->kuserinfo->kui_user_sp;

	return sysctl_copy_out(&top, sizeof(top), oldp, oldlenp);
}

/* hw.availpages (sysconf(_SC_PHYS_PAGES)): the pages of hw.physmem64. */
static int
availpages(void *oldp, size_t *oldlenp)
{
	static const int name[2] = { 6, 13 };
	uint64_t mem = 0;
	size_t len = sizeof(mem);
	long pages;
	int r;

	if ((r = shim_mib_sysctl(name, 2, &mem, &len, NULL, 0)) != 0)
		return r;
	pages = (long) (mem / 4096);
	return sysctl_copy_out(&pages, sizeof(pages), oldp, oldlenp);
}

int
shim_mib_sysctl(const int *name, unsigned int namelen, void *oldp,
	size_t *oldlenp, const void *newp, size_t newlen)
{
	message m;
	uint64_t res;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_mib_sysctl.oldp = (vir_bytes) oldp;
	m.m_lc_mib_sysctl.oldlen = oldlenp != NULL ? *oldlenp : 0;
	m.m_lc_mib_sysctl.newp = (vir_bytes) newp;
	m.m_lc_mib_sysctl.newlen = newlen;
	m.m_lc_mib_sysctl.namelen = namelen;
	m.m_lc_mib_sysctl.namep = (vir_bytes) name;
	memcpy(m.m_lc_mib_sysctl.name, name, sizeof(*name) * namelen);
	r = shim_call(MIB_PROC_NR, MIB_SYSCTL, &m, &res);
	if (oldlenp != NULL && (r == 0 || r == FBSD_ENOMEM))
		*oldlenp = m.m_mib_lc_sysctl.oldlen;
	return r;
}

/* The number of batteries of the ACPI service (ACPIIO_BATT_GET_UNITS on
 * /dev/acpi), or 0.
 */
static int
battery_units(void)
{
	static const char path[] = "/dev/acpi";
	message m;
	uint64_t fd, res;
	int units = 0;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_path.len = sizeof(path);
	m.m_lc_vfs_path.name = (vir_bytes) path;
	memcpy(m.m_lc_vfs_path.buf, path, sizeof(path));
	m.m_lc_vfs_path.flags = O_RDONLY | O_CLOEXEC;
	if (shim_call(VFS_PROC_NR, VFS_OPEN, &m, &fd) != 0)
		return 0;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_ioctl.fd = (int) fd;
	m.m_lc_vfs_ioctl.req = ACPIIO_BATT_GET_UNITS;
	m.m_lc_vfs_ioctl.arg = (vir_bytes) &units;
	if (shim_call(VFS_PROC_NR, VFS_IOCTL, &m, &res) != 0)
		units = 0;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_close.fd = (int) fd;
	(void) shim_call(VFS_PROC_NR, VFS_CLOSE, &m, &res);
	return units;
}

/* Get the value of node 'n', and set it to 'newp' if it is not NULL. Only
 * the MINIX nodes can change; MIB checks the permissions.
 */
static int
node_get(const struct node *n, void *oldp, size_t *oldlenp, const void *newp,
	size_t newlen)
{
	size_t len;
	int iv;

	if (n->kind == K_MIB) {
		for (len = 0; len < 4 && n->mmib[len] != 0; len++)
			;
		return shim_mib_sysctl(n->mmib, len, oldp, oldlenp, newp,
		    newlen);
	}
	if (newp != NULL)
		return FBSD_EPERM;
	switch (n->kind) {
	case K_STR:
		for (len = 0; n->str[len] != '\0'; len++)
			;
		return sysctl_copy_out(n->str, len + 1, oldp, oldlenp);
	case K_INT:
		iv = (int) n->val;
		return sysctl_copy_out(&iv, sizeof(iv), oldp, oldlenp);
	case K_LONG:
		return sysctl_copy_out(&n->val, sizeof(n->val), oldp, oldlenp);
	case K_FUNC:
		return n->func(oldp, oldlenp);
	case K_BATT:
		if (n->val >= battery_units())
			return FBSD_ENOENT;
		return sysctl_copy_out("battery", sizeof("battery"), oldp,
		    oldlenp);
	case K_MIB:
		break;
	}
	return FBSD_ENOENT;
}

/* kern.proc.sigtramp.<pid> ({ 1, 14, 41, pid }): struct kinfo_sigtramp,
 * the place of the signal trampoline. All processes have it at the same
 * address.
 */
static int
sigtramp(void *oldp, size_t *oldlenp)
{
	uint64_t ks[6];

	memset(ks, 0, sizeof(ks));
	shim_sigtramp(&ks[0], &ks[1]);
	return sysctl_copy_out(ks, sizeof(ks), oldp, oldlenp);
}

/* sysctl.name2oid ({ 0, 3 }): the number of a name. */
static int
name2oid(const char *name, size_t namelen, void *oldp, size_t *oldlenp)
{
	size_t i;

	if (namelen > 0 && name[namelen - 1] == '\0')
		namelen--;
	for (i = 0; i < NNODES; i++)
		if (str_eq(nodes[i].name, name, namelen))
			return sysctl_copy_out(nodes[i].mib, nodes[i].len * sizeof(int),
			    oldp, oldlenp);
	return FBSD_ENOENT;
}

/* __sysctl(int *name, u_int namelen, void *old, size_t *oldlenp,
 * const void *new, size_t newlen)
 */
int
sys_sysctl(struct shim_frame *f)
{
	const int *name = (const int *) f->rdi;
	unsigned int namelen = (unsigned int) f->rsi, i, j;
	size_t *oldlenp = (size_t *) f->r10;
	size_t dummy = 0;

	f->result = 0;
	if (namelen < 2 || namelen > 24)
		return FBSD_EINVAL;
	if (oldlenp == NULL)
		oldlenp = &dummy;
	if (namelen == 4 && name[0] == 1 && name[1] == 14 && name[2] == 41)
		return sigtramp((void *) f->rdx, oldlenp);
	if (namelen == 6 && name[0] == 4 && name[1] == 17 && name[2] == 0 &&
	    (name[4] == 3 || name[4] == 5))	/* net.route.0.<af>.iflist */
		return shim_route_iflist(name, (void *) f->rdx, oldlenp);
	if (namelen >= 3 && name[0] == 1 && name[1] == 14)	/* kern.proc */
		return shim_kern_proc(name, namelen, (void *) f->rdx,
		    oldlenp);
	if (name[0] == 0 && name[1] == 3)
		return name2oid((const char *) f->r8, f->r9, (void *) f->rdx,
		    oldlenp);
	for (i = 0; i < NNODES; i++) {
		if (nodes[i].len != namelen)
			continue;
		for (j = 0; j < namelen && nodes[i].mib[j] == name[j]; j++)
			;
		if (j == namelen)
			return node_get(&nodes[i], (void *) f->rdx, oldlenp,
			    (const void *) f->r8, f->r9);
	}
	return FBSD_ENOENT;
}

/* __sysctlbyname(const char *name, size_t namelen, void *old,
 * size_t *oldlenp, void *new, size_t newlen)
 */
int
sys_sysctlbyname(struct shim_frame *f)
{
	const char *name = (const char *) f->rdi;
	size_t namelen = f->rsi, i;
	size_t *oldlenp = (size_t *) f->r10;
	size_t dummy = 0;

	f->result = 0;
	if (oldlenp == NULL)
		oldlenp = &dummy;
	for (i = 0; i < NNODES; i++)
		if (str_eq(nodes[i].name, name, namelen))
			return node_get(&nodes[i], (void *) f->rdx, oldlenp,
			    (const void *) f->r8, f->r9);
	return FBSD_ENOENT;
}

/* getrandom(void *buf, size_t buflen, unsigned int flags): from
 * /dev/urandom of MINIX.
 */
int
sys_getrandom(struct shim_frame *f)
{
	static const char path[] = "/dev/urandom";
	message m;
	uint64_t fd, res;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_path.len = sizeof(path);
	m.m_lc_vfs_path.name = (vir_bytes) path;
	memcpy(m.m_lc_vfs_path.buf, path, sizeof(path));
	m.m_lc_vfs_path.flags = O_RDONLY | O_CLOEXEC;
	if ((r = shim_call(VFS_PROC_NR, VFS_OPEN, &m, &fd)) != 0)
		return r;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readwrite.fd = (int) fd;
	m.m_lc_vfs_readwrite.buf = (vir_bytes) f->rdi;
	m.m_lc_vfs_readwrite.len = f->rsi;
	r = shim_call(VFS_PROC_NR, VFS_READ, &m, &f->result);
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_close.fd = (int) fd;
	(void) shim_call(VFS_PROC_NR, VFS_CLOSE, &m, &res);
	return r;
}
