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
 * The values are for all present batteries together. The AML methods of
 * the batteries can be slow (on laptops they read the embedded controller),
 * thus the values stay in a cache for info_expire seconds. A read of
 * hw.acpi does not run AML when the cache is valid.
 */
#include <minix/driver.h>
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
	/* From _BIF or _BIX. */
	u32_t unit;		/* 0: mW and mWh, 1: mA and mAh */
	u32_t dcap;		/* design capacity */
	u32_t lfcap;		/* last full charge capacity */
	u32_t dvol;		/* design voltage, mV */
	/* From _BST. */
	u32_t state;
	u32_t rate;
	u32_t cap;		/* remaining capacity */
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

/*
 * Read _BIX or _BIF. _BIX has a revision in element 0, then the elements
 * of _BIF in the same order.
 */
static int battery_read_bif(struct battery *b)
{
	ACPI_OBJECT *pkg;
	ACPI_BUFFER buf;
	unsigned int base;

	if ((pkg = eval_pkg(b->handle, "_BIX", &buf)) != NULL)
		base = 1;
	else if ((pkg = eval_pkg(b->handle, "_BIF", &buf)) != NULL)
		base = 0;
	else
		return FALSE;

	b->unit = pkg_int(pkg, base + 0);
	b->dcap = pkg_int(pkg, base + 1);
	b->lfcap = pkg_int(pkg, base + 2);
	b->dvol = pkg_int(pkg, base + 4);
	ACPI_FREE(buf.Pointer);

	/* A battery that does not know its full capacity uses its design. */
	if (b->lfcap == BATT_UNKNOWN || b->lfcap == 0)
		b->lfcap = b->dcap;
	return TRUE;
}

static int battery_read_bst(struct battery *b)
{
	ACPI_OBJECT *pkg;
	ACPI_BUFFER buf;

	if ((pkg = eval_pkg(b->handle, "_BST", &buf)) == NULL)
		return FALSE;
	b->state = pkg_int(pkg, 0);
	b->rate = pkg_int(pkg, 1);
	b->cap = pkg_int(pkg, 2);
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
	if (b->unit == 0)
		return v;
	if (b->dvol == BATT_UNKNOWN || b->dvol == 0)
		return BATT_UNKNOWN;
	return (u32_t)((u64_t)v * b->dvol / 1000);
}

static void battery_update(struct battery *b, clock_t now, clock_t hz)
{
	UINT64 sta;

	/* A battery without _STA is always present. */
	if (eval_int(b->handle, "_STA", &sta) && !(sta & STA_BATTERY)) {
		b->present = FALSE;
		b->bif_time = 0;
		return;
	}

	if (b->bif_time == 0 || now - b->bif_time >= BIF_EXPIRE * hz) {
		if (!battery_read_bif(b)) {
			b->present = FALSE;
			return;
		}
		b->bif_time = now;
	}

	b->present = battery_read_bst(b);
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

		cap = to_mw(b, b->cap);
		lfcap = to_mw(b, b->lfcap);
		rate = to_mw(b, b->rate);
		if (b->state != BATT_UNKNOWN)
			state |= b->state & ACPI_BATT_STAT_BST_MASK;
		if (cap == BATT_UNKNOWN || lfcap == BATT_UNKNOWN || lfcap == 0)
			continue;
		/* Some batteries give a remaining capacity above the full. */
		total_cap += cap < lfcap ? cap : lfcap;
		total_lfcap += lfcap;
		if (b->state != BATT_UNKNOWN &&
		    (b->state & ACPI_BATT_STAT_DISCHARG) &&
		    rate != BATT_UNKNOWN)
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
