#ifndef _MINIX_ACPIIO_H
#define _MINIX_ACPIIO_H

/*
 * The ioctls of /dev/acpi for the batteries and the AC adapter. The
 * structures, the numbers and the meaning are those of FreeBSD
 * (<dev/acpica/acpiio.h>), so that FreeBSD programs (acpiconf, UPower) use
 * /dev/acpi without changes. The ACPI service serves them
 * (minix/drivers/power/acpi/battery.c).
 */

#include <sys/types.h>
#include <sys/ioccom.h>
#include <stdint.h>

/* The values of one battery, or of all (unit ACPI_BATTERY_ALL_UNITS). */
struct acpi_battinfo {
	int	cap;			/* remaining capacity, percent */
	int	min;			/* remaining time, minutes */
	int	state;			/* ACPI_BATT_STAT_* bits */
	int	rate;			/* rate: of one battery in its units
					   (mA or mW), of all in mW */
};

#define ACPI_CMBAT_MAXSTRLEN	32

/* The values of _BIF. */
struct acpi_bif {
	uint32_t units;			/* ACPI_BIF_UNITS_* */
#define ACPI_BIF_UNITS_MW	0	/* capacity in mWh, rate in mW */
#define ACPI_BIF_UNITS_MA	1	/* capacity in mAh, rate in mA */
	uint32_t dcap;			/* design capacity */
	uint32_t lfcap;			/* last full charge capacity */
	uint32_t btech;			/* battery technology */
	uint32_t dvol;			/* design voltage, mV */
	uint32_t wcap;			/* warning capacity */
	uint32_t lcap;			/* low capacity */
	uint32_t gra1;			/* granularity from warning to low */
	uint32_t gra2;			/* granularity from full to warning */
	char model[ACPI_CMBAT_MAXSTRLEN];
	char serial[ACPI_CMBAT_MAXSTRLEN];
	char type[ACPI_CMBAT_MAXSTRLEN];
	char oeminfo[ACPI_CMBAT_MAXSTRLEN];
};

/*
 * The values of _BIX. The first fields are those of struct acpi_bif, in
 * the same order (not the order of _BIX).
 */
struct acpi_bix {
	uint32_t units;
#define ACPI_BIX_UNITS_MW	0
#define ACPI_BIX_UNITS_MA	1
	uint32_t dcap;
	uint32_t lfcap;
	uint32_t btech;
	uint32_t dvol;
	uint32_t wcap;
	uint32_t lcap;
	uint32_t gra1;
	uint32_t gra2;
	char model[ACPI_CMBAT_MAXSTRLEN];
	char serial[ACPI_CMBAT_MAXSTRLEN];
	char type[ACPI_CMBAT_MAXSTRLEN];
	char oeminfo[ACPI_CMBAT_MAXSTRLEN];
	uint16_t rev;			/* ACPI_BIX_REV_* */
#define ACPI_BIX_REV_0		0	/* _BIX of ACPI 4.0 */
#define ACPI_BIX_REV_1		1	/* _BIX of ACPI 6.0 */
#define ACPI_BIX_REV_BIF	0xffff	/* the values come from _BIF */
	uint32_t cycles;		/* cycle count */
	uint32_t accuracy;		/* measurement accuracy */
	uint32_t stmax;			/* maximum sampling time */
	uint32_t stmin;			/* minimum sampling time */
	uint32_t aimax;			/* maximum average interval */
	uint32_t aimin;			/* minimum average interval */
	uint32_t scap;			/* swapping capability (ACPI 6.0) */
	uint8_t bix_reserved[58];
};

/* The values of _BST. */
struct acpi_bst {
	uint32_t state;			/* ACPI_BATT_STAT_* bits */
	uint32_t rate;			/* present rate */
	uint32_t cap;			/* remaining capacity */
	uint32_t volt;			/* present voltage, mV */
};

/* The bits of the battery state (the first three are those of _BST). */
#define ACPI_BATT_STAT_DISCHARG		0x0001
#define ACPI_BATT_STAT_CHARGING		0x0002
#define ACPI_BATT_STAT_CRITICAL		0x0004
#define ACPI_BATT_STAT_INVALID		\
	(ACPI_BATT_STAT_DISCHARG | ACPI_BATT_STAT_CHARGING)
#define ACPI_BATT_STAT_BST_MASK		\
	(ACPI_BATT_STAT_INVALID | ACPI_BATT_STAT_CRITICAL)
/* The battery is not present. */
#define ACPI_BATT_STAT_NOT_PRESENT	ACPI_BATT_STAT_BST_MASK

/* The argument of the battery ioctls with a struct acpi_bif. */
union acpi_battery_ioctl_arg_v1 {
	int			unit;	/* in: battery, or ALL_UNITS */
	struct acpi_battinfo	battinfo;
	struct acpi_bif		bif;
	struct acpi_bst		bst;
};

/* The argument of the battery ioctls. */
union acpi_battery_ioctl_arg {
	int			unit;	/* in: battery, or ALL_UNITS */
	struct acpi_battinfo	battinfo;
	struct acpi_bix		bix;
	struct acpi_bif		bif;
	struct acpi_bst		bst;
};

#define ACPI_BATTERY_ALL_UNITS	(-1)
#define ACPI_BATT_UNKNOWN	0xffffffff	/* a value of _BST is unknown */

#define ACPIIO_BATT_GET_UNITS	_IOR('B', 0x01, int)
#define ACPIIO_BATT_GET_BATTINFO _IOWR('B', 0x03, union acpi_battery_ioctl_arg)
#define ACPIIO_BATT_GET_BATTINFO_V1 \
	_IOWR('B', 0x03, union acpi_battery_ioctl_arg_v1)
#define ACPIIO_BATT_GET_BIF	_IOWR('B', 0x10, union acpi_battery_ioctl_arg_v1)
#define ACPIIO_BATT_GET_BIX	_IOWR('B', 0x10, union acpi_battery_ioctl_arg)
#define ACPIIO_BATT_GET_BST	_IOWR('B', 0x11, union acpi_battery_ioctl_arg)
#define ACPIIO_BATT_GET_BST_V1	_IOWR('B', 0x11, union acpi_battery_ioctl_arg_v1)

/* 1 on AC power, 0 on battery power. */
#define ACPIIO_ACAD_GET_STATUS	_IOR('A', 1, int)

#endif /* _MINIX_ACPIIO_H */
