#ifndef __ACPI_POWER_H__
#define __ACPI_POWER_H__

#include <minix/ipc.h>

/* ec.c: the embedded controller, which the battery methods use. */
void ec_init(void);

/*
 * battery.c: the batteries and the AC adapter, in sysctl hw.acpi and in
 * the ioctls of /dev/acpi.
 */
void battery_init(void);
void battery_cdev_process(message *m, int ipc_status);

#endif /* __ACPI_POWER_H__ */
