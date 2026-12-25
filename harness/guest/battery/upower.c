/*
 * A FreeBSD program: find and read the batteries as the FreeBSD backend of
 * UPower does it (src/freebsd of UPower). The battery suite compiles it
 * against FreeBSD 15 and runs it on the shim, with the SSDT of aml.py.
 *
 * UPower finds the batteries with the sysctls dev.battery.N.%driver of the
 * newbus tree of FreeBSD. MINIX has no newbus, so the shim gives these
 * names for the battery units of /dev/acpi. A unit that does not exist
 * must give ENOENT, because UPower counts the units until the first name
 * that does not exist. Then UPower reads each unit with the ioctls
 * ACPIIO_BATT_GET_BIF, ACPIIO_BATT_GET_BST and ACPIIO_BATT_GET_BATTINFO,
 * and the AC adapter with hw.acpi.acline.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <dev/acpica/acpiio.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s\n", what);
	failures++;
}

int
main(void)
{
	char name[64], driver[32];
	union acpi_battery_ioctl_arg arg;
	size_t len;
	int fd, i, units, acline;

	len = sizeof(units);
	if (sysctlbyname("hw.acpi.battery.units", &units, &len, NULL, 0) != 0)
		fail("hw.acpi.battery.units does not exist");

	/* SSDT: BAT0 and BAT1 are present, BAT2 is not present. */
	for (i = 0; i < 4; i++) {
		snprintf(name, sizeof(name), "dev.battery.%d.%%driver", i);
		len = sizeof(driver);
		memset(driver, 0, sizeof(driver));
		if (sysctlbyname(name, driver, &len, NULL, 0) != 0) {
			if (i < 3) {
				printf("FAIL: %s: %s\n", name, strerror(errno));
				failures++;
			} else if (errno != ENOENT) {
				printf("FAIL: %s: %s, not ENOENT\n", name,
				    strerror(errno));
				failures++;
			}
			continue;
		}
		if (i >= 3)
			printf("FAIL: %s exists\n", name);
		else if (strcmp(driver, "battery") != 0)
			printf("FAIL: %s is \"%s\"\n", name, driver);
		else
			continue;
		failures++;
	}

	fd = open("/dev/acpi", O_RDONLY);
	if (fd < 0) {
		fail("open /dev/acpi");
		return 1;
	}
	memset(&arg, 0, sizeof(arg));
	arg.unit = 0;
	if (ioctl(fd, ACPIIO_BATT_GET_BIF, &arg) != 0)
		fail("ACPIIO_BATT_GET_BIF of unit 0");
	else if (arg.bif.dcap != 4000 || arg.bif.units != ACPI_BIF_UNITS_MA ||
	    strcmp(arg.bif.model, "MXH0") != 0)
		fail("the BIF of unit 0 is not that of BAT0");
	memset(&arg, 0, sizeof(arg));
	arg.unit = 0;
	if (ioctl(fd, ACPIIO_BATT_GET_BST, &arg) != 0)
		fail("ACPIIO_BATT_GET_BST of unit 0");
	else if (arg.bst.state != ACPI_BATT_STAT_DISCHARG ||
	    arg.bst.cap != 1900)
		fail("the BST of unit 0 is not that of BAT0");
	memset(&arg, 0, sizeof(arg));
	arg.unit = 1;
	if (ioctl(fd, ACPIIO_BATT_GET_BATTINFO, &arg) != 0)
		fail("ACPIIO_BATT_GET_BATTINFO of unit 1");
	else if (arg.battinfo.cap != 100)
		fail("the charge of unit 1 is not 100%");
	close(fd);

	len = sizeof(acline);
	if (sysctlbyname("hw.acpi.acline", &acline, &len, NULL, 0) != 0)
		fail("hw.acpi.acline does not exist");
	else if (acline != 0)
		fail("hw.acpi.acline is not 0");

	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
