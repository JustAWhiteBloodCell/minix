/*
 * The batteries (PNP0C0A) and the AC adapters (ACPI0003) of ACPI.
 *
 * The values go to the MIB service as the sysctl subtree hw.acpi, with the
 * names and the meaning of FreeBSD:
 *
 *   hw.acpi.acline		1 on AC power, 0 on battery, -1 unknown
 *   hw.acpi.battery.life	the remaining capacity in percent, or -1
 *   hw.acpi.battery.time	the remaining time in minutes, or -1
 *   hw.acpi.battery.state	ACPI_BATT_STAT_* bits of <minix/acpi.h>
 *   hw.acpi.battery.rate	the discharge rate in mW
 *   hw.acpi.battery.units	the number of batteries that are present
 *   hw.acpi.battery.info_expire	the time of the cache, in seconds
 *
 * The values are for all present batteries together. The character device
 * /dev/acpi gives the values of each battery with the ioctls of FreeBSD
 * (<minix/acpiio.h>), for acpiconf(8) and UPower.
 *
 * The AML methods of the batteries can be slow (on laptops they read the
 * embedded controller), thus the values stay in a cache for info_expire
 * seconds. A sysctl or an ioctl does not run AML when the cache is valid.
 */
#include <minix/driver.h>
#include <minix/chardriver.h>
#include <minix/rmib.h>
#include <minix/acpi.h>
#include <acpi.h>

#include "power.h"

#define MAX_BATTERIES	4
#define MAX_ADAPTERS	2

/* The cache time of the values, in seconds (FreeBSD has the same). */
#define INFO_EXPIRE	2

/* _BIF is read again after this many seconds (the full capacity changes). */
#define BIF_EXPIRE	60

#define BATT_UNKNOWN	0xffffffffU

/* The bits of _STA. */
#define STA_BATTERY	0x10

struct battery {
	ACPI_HANDLE handle;
	int present;
	clock_t bif_time;	/* the time of the last _BIF, 0 if none */
	struct acpi_bix bix;	/* from _BIX or _BIF */
	struct acpi_bst bst;	/* from _BST */
	struct acpi_battinfo bi;	/* computed from bix and bst */
};

static struct battery batteries[MAX_BATTERIES];
static unsigned int nbatteries;
static ACPI_HANDLE adapters[MAX_ADAPTERS];
static unsigned int nadapters;

/* The cache of the values of the sysctl nodes. */
static struct {
	clock_t time;		/* the time of the values, 0 if none */
	int acline;
	int life;
	int min;
	int state;
	int rate;
	int units;
} info;

static int info_expire = INFO_EXPIRE;

/*
 * Get an element of a package as an integer. Return BATT_UNKNOWN if the
 * element is missing or is not an integer.
 */
static u32_t pkg_int(ACPI_OBJECT *pkg, unsigned int i)
{
	ACPI_OBJECT *obj;

	if (i >= pkg->Package.Count)
		return BATT_UNKNOWN;
	obj = &pkg->Package.Elements[i];
	if (obj->Type != ACPI_TYPE_INTEGER)
		return BATT_UNKNOWN;
	return (u32_t)obj->Integer.Value;
}

static int eval_int(ACPI_HANDLE handle, char *name, UINT64 *val)
{
	ACPI_OBJECT obj;
	ACPI_BUFFER buf;

	buf.Length = sizeof(obj);
	buf.Pointer = &obj;
	if (ACPI_FAILURE(AcpiEvaluateObjectTyped(handle, name, NULL, &buf,
	    ACPI_TYPE_INTEGER)))
		return FALSE;
	*val = obj.Integer.Value;
	return TRUE;
}

/*
 * Evaluate a method that returns a package. On success, the caller must
 * free buf->Pointer with ACPI_FREE.
 */
static ACPI_OBJECT *eval_pkg(ACPI_HANDLE handle, char *name, ACPI_BUFFER *buf)
{
	buf->Length = ACPI_ALLOCATE_BUFFER;
	buf->Pointer = NULL;
	if (ACPI_FAILURE(AcpiEvaluateObjectTyped(handle, name, NULL, buf,
	    ACPI_TYPE_PACKAGE)))
		return NULL;
	return buf->Pointer;
}

/* Copy a string or buffer element of a package to dst. */
static void pkg_str(ACPI_OBJECT *pkg, unsigned int i, char *dst)
{
	ACPI_OBJECT *obj;
	size_t len = 0;

	memset(dst, 0, ACPI_CMBAT_MAXSTRLEN);
	if (i >= pkg->Package.Count)
		return;
	obj = &pkg->Package.Elements[i];
	if (obj->Type == ACPI_TYPE_STRING) {
		len = obj->String.Length;
		if (len > ACPI_CMBAT_MAXSTRLEN - 1)
			len = ACPI_CMBAT_MAXSTRLEN - 1;
		memcpy(dst, obj->String.Pointer, len);
	} else if (obj->Type == ACPI_TYPE_BUFFER) {
		len = obj->Buffer.Length;
		if (len > ACPI_CMBAT_MAXSTRLEN - 1)
			len = ACPI_CMBAT_MAXSTRLEN - 1;
		memcpy(dst, obj->Buffer.Pointer, len);
	}
}

/*
 * Read _BIX, or _BIF if the battery has no _BIX. struct acpi_bix has the
 * fields of _BIF first, thus the elements of _BIX go to other places.
 */
static int battery_read_bif(struct battery *b)
{
	struct acpi_bix bix, *x = &bix;
	ACPI_OBJECT *pkg;
	ACPI_BUFFER buf;

	memset(x, 0, sizeof(*x));
	if ((pkg = eval_pkg(b->handle, "_BIX", &buf)) != NULL) {
		x->rev = pkg_int(pkg, 0);
		x->units = pkg_int(pkg, 1);
		x->dcap = pkg_int(pkg, 2);
		x->lfcap = pkg_int(pkg, 3);
		x->btech = pkg_int(pkg, 4);
		x->dvol = pkg_int(pkg, 5);
		x->wcap = pkg_int(pkg, 6);
		x->lcap = pkg_int(pkg, 7);
		x->cycles = pkg_int(pkg, 8);
		x->accuracy = pkg_int(pkg, 9);
		x->stmax = pkg_int(pkg, 10);
		x->stmin = pkg_int(pkg, 11);
		x->aimax = pkg_int(pkg, 12);
		x->aimin = pkg_int(pkg, 13);
		x->gra1 = pkg_int(pkg, 14);
		x->gra2 = pkg_int(pkg, 15);
		pkg_str(pkg, 16, x->model);
		pkg_str(pkg, 17, x->serial);
		pkg_str(pkg, 18, x->type);
		pkg_str(pkg, 19, x->oeminfo);
		if (x->rev >= ACPI_BIX_REV_1)
			x->scap = pkg_int(pkg, 20);
	} else if ((pkg = eval_pkg(b->handle, "_BIF", &buf)) != NULL) {
		x->rev = ACPI_BIX_REV_BIF;
		x->units = pkg_int(pkg, 0);
		x->dcap = pkg_int(pkg, 1);
		x->lfcap = pkg_int(pkg, 2);
		x->btech = pkg_int(pkg, 3);
		x->dvol = pkg_int(pkg, 4);
		x->wcap = pkg_int(pkg, 5);
		x->lcap = pkg_int(pkg, 6);
		x->gra1 = pkg_int(pkg, 7);
		x->gra2 = pkg_int(pkg, 8);
		pkg_str(pkg, 9, x->model);
		pkg_str(pkg, 10, x->serial);
		pkg_str(pkg, 11, x->type);
		pkg_str(pkg, 12, x->oeminfo);
	} else
		return FALSE;

	ACPI_FREE(buf.Pointer);
	b->bix = bix;
	return TRUE;
}

static int battery_read_bst(struct battery *b)
{
	ACPI_OBJECT *pkg;
	ACPI_BUFFER buf;

	if ((pkg = eval_pkg(b->handle, "_BST", &buf)) == NULL)
		return FALSE;
	b->bst.state = pkg_int(pkg, 0);
	b->bst.rate = pkg_int(pkg, 1);
	b->bst.cap = pkg_int(pkg, 2);
	b->bst.volt = pkg_int(pkg, 3);
	ACPI_FREE(buf.Pointer);
	return TRUE;
}

/*
 * Convert a value in mA or mAh to mW or mWh with the design voltage, as
 * FreeBSD does. Return BATT_UNKNOWN if the value or the voltage is not
 * known.
 */
static u32_t to_mw(const struct battery *b, u32_t v)
{
	if (v == BATT_UNKNOWN)
		return BATT_UNKNOWN;
	if (b->bix.units == ACPI_BIF_UNITS_MW)
		return v;
	if (b->bix.dvol == BATT_UNKNOWN || b->bix.dvol == 0)
		return BATT_UNKNOWN;
	return (u32_t)((u64_t)v * b->bix.dvol / 1000);
}

/* The full capacity in mWh. A battery that does not know it uses its design. */
static u32_t full_mwh(const struct battery *b)
{
	u32_t lfcap = b->bix.lfcap;

	if (lfcap == BATT_UNKNOWN || lfcap == 0)
		lfcap = b->bix.dcap;
	return lfcap != 0 ? to_mw(b, lfcap) : BATT_UNKNOWN;
}

/* The remaining capacity in mWh, at most the full capacity. */
static u32_t remaining_mwh(const struct battery *b)
{
	u32_t cap = to_mw(b, b->bst.cap), lfcap = full_mwh(b);

	if (cap != BATT_UNKNOWN && lfcap != BATT_UNKNOWN && cap > lfcap)
		cap = lfcap;
	return cap;
}

static int discharging(const struct battery *b)
{
	return b->bst.state != BATT_UNKNOWN &&
	    (b->bst.state & ACPI_BATT_STAT_DISCHARG);
}

/*
 * Compute the struct acpi_battinfo of one battery. For one battery, the
 * rate is in the units of the battery (mA or mW), as acpiconf(8) of
 * FreeBSD expects; for all batteries together it is in mW.
 */
static void battery_info(struct battery *b)
{
	struct acpi_battinfo *bi = &b->bi;
	u32_t cap, lfcap, rate;

	if (!b->present) {
		bi->cap = bi->min = bi->rate = -1;
		bi->state = ACPI_BATT_STAT_NOT_PRESENT;
		return;
	}
	cap = remaining_mwh(b);
	lfcap = full_mwh(b);
	rate = to_mw(b, b->bst.rate);
	bi->state = b->bst.state != BATT_UNKNOWN ?
	    (int)(b->bst.state & ACPI_BATT_STAT_BST_MASK) : 0;
	bi->cap = cap != BATT_UNKNOWN && lfcap != BATT_UNKNOWN ?
	    (int)((u64_t)cap * 100 / lfcap) : -1;
	bi->rate = b->bst.rate != BATT_UNKNOWN ? (int)b->bst.rate : -1;
	bi->min = discharging(b) && cap != BATT_UNKNOWN &&
	    rate != BATT_UNKNOWN && rate > 0 ? (int)((u64_t)cap * 60 / rate) : -1;
}

static void battery_update(struct battery *b, clock_t now, clock_t hz)
{
	UINT64 sta;

	/* A battery without _STA is always present. */
	if (eval_int(b->handle, "_STA", &sta) && !(sta & STA_BATTERY)) {
		b->present = FALSE;
		b->bif_time = 0;
	} else {
		/* If a new read of _BIF fails, the last values stay. */
		if ((b->bif_time == 0 || now - b->bif_time >= BIF_EXPIRE * hz) &&
		    battery_read_bif(b))
			b->bif_time = now != 0 ? now : 1;
		b->present = b->bif_time != 0 && battery_read_bst(b);
	}
	battery_info(b);
}

/* Read the batteries and the adapters again, if the cache is too old. */
static void info_update(void)
{
	u64_t total_cap = 0, total_lfcap = 0, total_rate = 0;
	clock_t now, hz;
	unsigned int i;
	struct battery *b;
	u32_t cap, lfcap, rate;
	UINT64 psr;
	int units = 0, state = 0;

	now = getticks();
	hz = sys_hz();
	if (info.time != 0 && now - info.time < info_expire * hz)
		return;
	/* The value 0 means that the cache is empty. */
	info.time = now != 0 ? now : 1;

	for (i = 0; i < nbatteries; i++) {
		b = &batteries[i];
		battery_update(b, now, hz);
		if (!b->present)
			continue;
		units++;
		state |= b->bi.state;

		cap = remaining_mwh(b);
		lfcap = full_mwh(b);
		rate = to_mw(b, b->bst.rate);
		if (cap == BATT_UNKNOWN || lfcap == BATT_UNKNOWN)
			continue;
		total_cap += cap;
		total_lfcap += lfcap;
		if (discharging(b) && rate != BATT_UNKNOWN)
			total_rate += rate;
	}

	info.units = units;
	info.state = units > 0 ? state : ACPI_BATT_STAT_NOT_PRESENT;
	info.life = total_lfcap > 0 ? (int)(total_cap * 100 / total_lfcap) : -1;
	info.rate = (int)total_rate;
	info.min = total_rate > 0 ? (int)(total_cap * 60 / total_rate) : -1;

	info.acline = -1;
	for (i = 0; i < nadapters; i++) {
		if (!eval_int(adapters[i], "_PSR", &psr))
			continue;
		info.acline = psr != 0;
		if (info.acline)
			break;
	}
}

/* The handler of the integer nodes: the node data points into info. */
static ssize_t info_func(struct rmib_call *call, struct rmib_node *node,
	struct rmib_oldp *oldp, struct rmib_newp *newp)
{

	info_update();
	return rmib_readwrite(call, node, oldp, newp);
}

#define INFO_NODE(field, name, desc) {					\
	.rnode_flags = CTLTYPE_INT | CTLFLAG_PERMANENT | CTLFLAG_READONLY, \
	.rnode_size = sizeof(int),					\
	.rnode_data = &info.field,					\
	.rnode_func = info_func,					\
	.rnode_name = name,						\
	.rnode_desc = desc						\
}

static struct rmib_node battery_table[] = {
	[HW_ACPI_BATTERY_LIFE]		= INFO_NODE(life, "life",
	    "the remaining capacity of the batteries in percent"),
	[HW_ACPI_BATTERY_TIME]		= INFO_NODE(min, "time",
	    "the remaining time of the batteries in minutes"),
	[HW_ACPI_BATTERY_STATE]		= INFO_NODE(state, "state",
	    "the state of the batteries"),
	[HW_ACPI_BATTERY_UNITS]		= INFO_NODE(units, "units",
	    "the number of batteries"),
	[HW_ACPI_BATTERY_RATE]		= INFO_NODE(rate, "rate",
	    "the discharge rate of the batteries in mW"),
	[HW_ACPI_BATTERY_INFO_EXPIRE]	= RMIB_INTPTR(RMIB_RO, &info_expire,
	    "info_expire", "the cache time of the battery values in seconds"),
};

static struct rmib_node acpi_table[] = {
	[HW_ACPI_ACLINE]	= INFO_NODE(acline, "acline",
	    "1 on AC power, 0 on battery power"),
	[HW_ACPI_BATTERY]	= RMIB_NODE(RMIB_RO, battery_table, "battery",
	    "the batteries"),
};

static struct rmib_node acpi_node =
    RMIB_NODE(RMIB_RO, acpi_table, "acpi", "ACPI");

/* Get the battery of an ioctl argument, or NULL for ALL_UNITS. */
static int ioctl_unit(endpoint_t endpt, cp_grant_id_t grant,
	struct battery **bp)
{
	int unit, r;

	if ((r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)&unit,
	    sizeof(unit))) != OK)
		return r;
	if (unit == ACPI_BATTERY_ALL_UNITS) {
		*bp = NULL;
		return OK;
	}
	if (unit < 0 || (unsigned int)unit >= nbatteries)
		return ENXIO;
	*bp = &batteries[unit];
	return OK;
}

static int ioctl_copyout(endpoint_t endpt, cp_grant_id_t grant, const void *p,
	size_t len)
{
	return sys_safecopyto(endpt, grant, 0, (vir_bytes)p, len);
}

/*
 * The ioctls of /dev/acpi. The unit of a battery is its place in the list
 * of PNP0C0A devices, from 0.
 */
static int acpi_ioctl(devminor_t minor, unsigned long request,
	endpoint_t endpt, cp_grant_id_t grant, int flags, endpoint_t user_endpt,
	cdev_id_t id)
{
	struct acpi_battinfo bi;
	struct acpi_bst bst;
	struct battery *b;
	int r, val;

	if (minor != 0)
		return ENXIO;
	info_update();

	switch (request) {
	case ACPIIO_BATT_GET_UNITS:
		val = nbatteries;
		return ioctl_copyout(endpt, grant, &val, sizeof(val));

	case ACPIIO_BATT_GET_BATTINFO:
	case ACPIIO_BATT_GET_BATTINFO_V1:
		if ((r = ioctl_unit(endpt, grant, &b)) != OK)
			return r;
		if (b != NULL)
			bi = b->bi;
		else {
			bi.cap = info.life;
			bi.min = info.min;
			bi.state = info.state;
			bi.rate = info.rate;
		}
		return ioctl_copyout(endpt, grant, &bi, sizeof(bi));

	case ACPIIO_BATT_GET_BIF:
	case ACPIIO_BATT_GET_BIX:
		if ((r = ioctl_unit(endpt, grant, &b)) != OK)
			return r;
		if (b == NULL || !b->present)
			return ENXIO;
		/* struct acpi_bif is the first part of struct acpi_bix. */
		return ioctl_copyout(endpt, grant, &b->bix,
		    request == ACPIIO_BATT_GET_BIX ? sizeof(struct acpi_bix) :
		    sizeof(struct acpi_bif));

	case ACPIIO_BATT_GET_BST:
	case ACPIIO_BATT_GET_BST_V1:
		if ((r = ioctl_unit(endpt, grant, &b)) != OK)
			return r;
		if (b == NULL)
			return ENXIO;
		if (b->present)
			bst = b->bst;
		else {
			bst.state = ACPI_BATT_STAT_NOT_PRESENT;
			bst.rate = bst.cap = bst.volt = ACPI_BATT_UNKNOWN;
		}
		return ioctl_copyout(endpt, grant, &bst, sizeof(bst));

	case ACPIIO_ACAD_GET_STATUS:
		if (info.acline < 0)
			return ENXIO;
		val = info.acline;
		return ioctl_copyout(endpt, grant, &val, sizeof(val));

	default:
		return ENOTTY;
	}
}

static int acpi_open(devminor_t minor, int access, endpoint_t user_endpt)
{
	return minor == 0 ? OK : ENXIO;
}

static int acpi_close(devminor_t minor)
{
	return OK;
}

static struct chardriver acpi_cdev = {
	.cdr_open	= acpi_open,
	.cdr_close	= acpi_close,
	.cdr_ioctl	= acpi_ioctl,
};

void battery_cdev_process(message *m, int ipc_status)
{
	chardriver_process(&acpi_cdev, m, ipc_status);
}

static ACPI_STATUS add_battery(ACPI_HANDLE handle, UINT32 level, void *ctx,
	void **retval)
{
	if (nbatteries < MAX_BATTERIES)
		batteries[nbatteries++].handle = handle;
	return AE_OK;
}

static ACPI_STATUS add_adapter(ACPI_HANDLE handle, UINT32 level, void *ctx,
	void **retval)
{
	if (nadapters < MAX_ADAPTERS)
		adapters[nadapters++] = handle;
	return AE_OK;
}

void battery_init(void)
{
	const int mib[] = { CTL_HW, HW_ACPI };
	int r;

	memset(batteries, 0, sizeof(batteries));
	nbatteries = 0;
	nadapters = 0;
	info.time = 0;
	AcpiGetDevices("PNP0C0A", add_battery, NULL, NULL);
	AcpiGetDevices("ACPI0003", add_adapter, NULL, NULL);

	if (nbatteries == 0 && nadapters == 0)
		return;

	printf("ACPI: %u batteries, %u AC adapters\n", nbatteries, nadapters);

	if ((r = rmib_register(mib, __arraycount(mib), &acpi_node)) != OK)
		printf("ACPI: cannot register sysctl hw.acpi: %d\n", r);
}
