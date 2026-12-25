#ifndef __ACPI_POWER_H__
#define __ACPI_POWER_H__

/* ec.c: the embedded controller, which the battery methods use. */
void ec_init(void);

/* battery.c: the batteries and the AC adapter, in sysctl hw.acpi. */
void battery_init(void);

#endif /* __ACPI_POWER_H__ */
