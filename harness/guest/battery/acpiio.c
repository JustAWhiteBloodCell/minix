/*
 * Check the battery ioctls of /dev/acpi (<minix/acpiio.h>) against the
 * SSDT of the battery suite (harness/mxh/aml.py, battery_ssdt_body):
 *
 *   BAT0 (unit 0): _BIF in mA and mAh, 11400 mV; 3800 of 4000 mAh full,
 *                  1900 mAh left, discharges at 1000 mA.
 *   BAT1 (unit 1): _BIF in mW and mWh; 23000 of 23000 mWh, idle.
 *   BAT2 (unit 2): not present.
 *   ADP0:          off line.
 *
 * FreeBSD programs (acpiconf, UPower) use the same ioctls. The program
 * writes a FAIL: line for each failure.
 */
#include <sys/ioctl.h>
#include <minix/acpiio.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf("\n");						\
		failures++;						\
	}								\
} while (0)

static int battinfo(int fd, int unit, struct acpi_battinfo *bi)
{
	union acpi_battery_ioctl_arg arg;

	memset(&arg, 0, sizeof(arg));
	arg.unit = unit;
	if (ioctl(fd, ACPIIO_BATT_GET_BATTINFO, &arg) != 0)
		return -1;
	*bi = arg.battinfo;
	return 0;
}

int main(void)
{
	union acpi_battery_ioctl_arg arg;
	union acpi_battery_ioctl_arg_v1 arg1;
	struct acpi_battinfo bi;
	int fd, val;

	if ((fd = open("/dev/acpi", O_RDONLY)) < 0) {
		printf("FAIL: open /dev/acpi: %s\n", strerror(errno));
		return 1;
	}

	CHECK(ioctl(fd, ACPIIO_BATT_GET_UNITS, &val) == 0 && val == 3,
	    "ACPIIO_BATT_GET_UNITS: %d, expected 3", val);

	CHECK(battinfo(fd, ACPI_BATTERY_ALL_UNITS, &bi) == 0 &&
	    bi.cap == 67 && bi.min == 235 && bi.state == 1 &&
	    bi.rate == 11400, "battinfo of all units: cap %d min %d state %d "
	    "rate %d, expected 67 235 1 11400", bi.cap, bi.min, bi.state,
	    bi.rate);
	/* For one battery, the rate is in the units of the battery (mA). */
	CHECK(battinfo(fd, 0, &bi) == 0 && bi.cap == 50 && bi.min == 114 &&
	    bi.state == 1 && bi.rate == 1000, "battinfo of unit 0: cap %d "
	    "min %d state %d rate %d, expected 50 114 1 1000", bi.cap, bi.min,
	    bi.state, bi.rate);
	CHECK(battinfo(fd, 1, &bi) == 0 && bi.cap == 100 && bi.min == -1 &&
	    bi.state == 0 && bi.rate == 0, "battinfo of unit 1: cap %d min %d "
	    "state %d rate %d, expected 100 -1 0 0", bi.cap, bi.min, bi.state,
	    bi.rate);
	CHECK(battinfo(fd, 2, &bi) == 0 &&
	    bi.state == ACPI_BATT_STAT_NOT_PRESENT, "battinfo of unit 2: "
	    "state %d, expected not present (7)", bi.state);
	CHECK(battinfo(fd, 3, &bi) != 0 && errno == ENXIO,
	    "battinfo of unit 3 (no battery) did not give ENXIO");

	memset(&arg, 0, sizeof(arg));
	arg.unit = 0;
	CHECK(ioctl(fd, ACPIIO_BATT_GET_BIX, &arg) == 0 &&
	    arg.bix.units == ACPI_BIX_UNITS_MA && arg.bix.dcap == 4000 &&
	    arg.bix.lfcap == 3800 && arg.bix.dvol == 11400 &&
	    arg.bix.wcap == 380 && arg.bix.gra2 == 10 &&
	    arg.bix.rev == ACPI_BIX_REV_BIF &&
	    strcmp(arg.bix.model, "MXH0") == 0 &&
	    strcmp(arg.bix.serial, "0001") == 0 &&
	    strcmp(arg.bix.type, "LION") == 0 &&
	    strcmp(arg.bix.oeminfo, "MXH") == 0,
	    "BIX of unit 0: units %u dcap %u lfcap %u dvol %u rev %u model "
	    "'%s'", arg.bix.units, arg.bix.dcap, arg.bix.lfcap, arg.bix.dvol,
	    arg.bix.rev, arg.bix.model);

	memset(&arg1, 0, sizeof(arg1));
	arg1.unit = 1;
	CHECK(ioctl(fd, ACPIIO_BATT_GET_BIF, &arg1) == 0 &&
	    arg1.bif.units == ACPI_BIF_UNITS_MW && arg1.bif.lfcap == 23000 &&
	    strcmp(arg1.bif.model, "MXH1") == 0,
	    "BIF of unit 1: units %u lfcap %u model '%s'", arg1.bif.units,
	    arg1.bif.lfcap, arg1.bif.model);

	memset(&arg, 0, sizeof(arg));
	arg.unit = 0;
	CHECK(ioctl(fd, ACPIIO_BATT_GET_BST, &arg) == 0 &&
	    arg.bst.state == 1 && arg.bst.rate == 1000 &&
	    arg.bst.cap == 1900 && arg.bst.volt == 11800,
	    "BST of unit 0: %u %u %u %u, expected 1 1000 1900 11800",
	    arg.bst.state, arg.bst.rate, arg.bst.cap, arg.bst.volt);

	memset(&arg, 0, sizeof(arg));
	arg.unit = 2;
	CHECK(ioctl(fd, ACPIIO_BATT_GET_BST, &arg) == 0 &&
	    arg.bst.state == ACPI_BATT_STAT_NOT_PRESENT,
	    "BST of unit 2: state %u, expected not present (7)",
	    arg.bst.state);
	arg.unit = 2;
	CHECK(ioctl(fd, ACPIIO_BATT_GET_BIX, &arg) != 0 && errno == ENXIO,
	    "BIX of unit 2 (not present) did not give ENXIO");

	val = -1;
	CHECK(ioctl(fd, ACPIIO_ACAD_GET_STATUS, &val) == 0 && val == 0,
	    "ACPIIO_ACAD_GET_STATUS: %d, expected 0", val);

	close(fd);
	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
