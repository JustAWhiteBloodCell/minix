/*
 * apm - show the state of the batteries and of the AC power.
 *
 * The values come from the sysctl subtree hw.acpi of the ACPI service
 * (minix/drivers/power/acpi/battery.c). The options and the output are
 * those of apm(8) of FreeBSD.
 */
#include <sys/types.h>
#include <sys/sysctl.h>

#include <minix/acpiio.h>

#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* The values of the -a and -b options of FreeBSD. */
#define AC_OFFLINE	0
#define AC_ONLINE	1
#define AC_UNKNOWN	255

#define BATT_HIGH	0
#define BATT_LOW	1
#define BATT_CRITICAL	2
#define BATT_CHARGING	3
#define BATT_UNKNOWN	255

/* Below this capacity (percent), the state is "low". */
#define LOW_LIFE	25

struct info {
	int acline;
	int life;
	int time;
	int state;
	int units;
	int rate;
};

static int get(const char *name, int *val)
{
	size_t len = sizeof(*val);

	if (sysctlbyname(name, val, &len, NULL, 0) != 0) {
		*val = -1;
		return -1;
	}
	return 0;
}

static int ac_status(const struct info *in)
{
	switch (in->acline) {
	case 0:		return AC_OFFLINE;
	case 1:		return AC_ONLINE;
	default:	return AC_UNKNOWN;
	}
}

static int batt_status(const struct info *in)
{
	if (in->units <= 0 || in->state == ACPI_BATT_STAT_NOT_PRESENT)
		return BATT_UNKNOWN;
	if (in->state & ACPI_BATT_STAT_CRITICAL)
		return BATT_CRITICAL;
	if (in->state & ACPI_BATT_STAT_CHARGING)
		return BATT_CHARGING;
	if (in->life >= 0 && in->life < LOW_LIFE)
		return BATT_LOW;
	return BATT_HIGH;
}

static void print_all(const struct info *in)
{
	static const char *ac[] = { "off-line", "on-line" };
	static const char *batt[] = { "high", "low", "critical", "charging" };
	int a = ac_status(in), b = batt_status(in);

	printf("AC Line status: %s\n", a == AC_UNKNOWN ? "unknown" : ac[a]);
	printf("Battery Status: %s\n", b == BATT_UNKNOWN ? "unknown" : batt[b]);
	if (in->life >= 0)
		printf("Remaining battery life: %d%%\n", in->life);
	else
		printf("Remaining battery life: unknown\n");
	if (in->time >= 0)
		printf("Remaining battery time: %d:%02d:00\n", in->time / 60,
		    in->time % 60);
	else
		printf("Remaining battery time: unknown\n");
	printf("Number of batteries: %d\n", in->units > 0 ? in->units : 0);
	if (in->rate > 0)
		printf("Present discharge rate: %d mW\n", in->rate);
}

static void usage(void)
{
	fprintf(stderr, "usage: apm [-ablt]\n");
	exit(1);
}

int main(int argc, char **argv)
{
	struct info in;
	int ch, any = 0;

	if (get("hw.acpi.battery.units", &in.units) != 0 &&
	    get("hw.acpi.acline", &in.acline) != 0)
		errx(1, "no ACPI battery or AC adapter information");
	get("hw.acpi.acline", &in.acline);
	get("hw.acpi.battery.life", &in.life);
	get("hw.acpi.battery.time", &in.time);
	get("hw.acpi.battery.state", &in.state);
	get("hw.acpi.battery.rate", &in.rate);

	while ((ch = getopt(argc, argv, "ablt")) != -1) {
		any = 1;
		switch (ch) {
		case 'a':
			printf("%d\n", ac_status(&in));
			break;
		case 'b':
			printf("%d\n", batt_status(&in));
			break;
		case 'l':
			printf("%d\n", in.life >= 0 ? in.life : 255);
			break;
		case 't':
			printf("%d\n", in.time >= 0 ? in.time * 60 : -1);
			break;
		default:
			usage();
		}
	}
	if (optind != argc)
		usage();
	if (!any)
		print_all(&in);
	return 0;
}
