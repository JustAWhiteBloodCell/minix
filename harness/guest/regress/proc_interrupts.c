/*
 * Check /proc/interrupts: the interrupt hooks of the kernel, with the IRQ
 * line and the service of each hook.
 *
 * To find why one driver stops when a different driver exits, it is
 * necessary to know which drivers share an IRQ line. MINIX-CS gave no way
 * to see the IRQ hooks of the kernel except a dump of the IS server on the
 * console (a function key).
 *
 * The file must have a line for each hook: the IRQ, the endpoint and the
 * label of the service (a name in /proc/service), and "masked" or nothing.
 * The keyboard driver (pckbd) has IRQ 1.
 */
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int
main(void)
{
	char line[256], label[64], extra[64], path[128];
	struct stat st;
	int irq, endpt, n, lines = 0, failures = 0, kbd = 0;
	FILE *fp;

	if ((fp = fopen("/proc/interrupts", "r")) == NULL) {
		printf("FAIL: cannot open /proc/interrupts\n");
		return 1;
	}
	while (fgets(line, sizeof(line), fp) != NULL) {
		lines++;
		extra[0] = '\0';
		n = sscanf(line, "%d %d %63s %63s", &irq, &endpt, label, extra);
		if (n < 3 || irq < 0 || irq > 255 ||
		    (n == 4 && strcmp(extra, "masked") != 0)) {
			printf("FAIL: bad line: %s", line);
			failures++;
			continue;
		}
		snprintf(path, sizeof(path), "/proc/service/%s", label);
		if (stat(path, &st) != 0) {
			printf("FAIL: %s is not a service: %s", label, line);
			failures++;
		}
		if (irq == 1 && strcmp(label, "pckbd") == 0)
			kbd = 1;
	}
	fclose(fp);
	if (lines == 0) {
		printf("FAIL: /proc/interrupts is empty\n");
		failures++;
	}
	if (!kbd) {
		printf("FAIL: no line for IRQ 1 of pckbd\n");
		failures++;
	}
	return failures != 0;
}
