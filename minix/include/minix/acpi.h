#include <sys/types.h>
#include <minix/ipc.h>

#define ACPI_REQ_GET_IRQ			1
#define ACPI_REQ_MAP_BRIDGE			2

/*
 * The sysctl subtree hw.acpi of the ACPI service. The names and the values
 * are those of FreeBSD.
 */
#define HW_ACPI				64	/* hw.acpi */
#define HW_ACPI_ACLINE			1	/* hw.acpi.acline */
#define HW_ACPI_BATTERY			2	/* hw.acpi.battery */

#define HW_ACPI_BATTERY_LIFE		1	/* percent, or -1 */
#define HW_ACPI_BATTERY_TIME		2	/* minutes, or -1 */
#define HW_ACPI_BATTERY_STATE		3	/* ACPI_BATT_STAT_* bits */
#define HW_ACPI_BATTERY_UNITS		4	/* number of batteries */
#define HW_ACPI_BATTERY_RATE		5	/* discharge rate, mW */
#define HW_ACPI_BATTERY_INFO_EXPIRE	6	/* cache time, seconds */

/* The bits of hw.acpi.battery.state (the bits of _BST). */
#define ACPI_BATT_STAT_DISCHARG		0x0001
#define ACPI_BATT_STAT_CHARGING		0x0002
#define ACPI_BATT_STAT_CRITICAL		0x0004
#define ACPI_BATT_STAT_BST_MASK		0x0007
/* No battery is present. */
#define ACPI_BATT_STAT_NOT_PRESENT	ACPI_BATT_STAT_BST_MASK

struct acpi_request_hdr {
	endpoint_t 	m_source; /* message header */
	u32_t		request;
};

/*
 * Message to request dev/pin translation to IRQ by acpi using the acpi routing
 * tables
 */
struct acpi_get_irq_req {
	struct acpi_request_hdr	hdr;
	u32_t			bus;
	u32_t			dev;
	u32_t			pin;
	u32_t			__padding[4];
};

/* response from acpi to acpi_get_irq_req */
struct acpi_get_irq_resp {
	endpoint_t 	m_source; /* message header */
	i32_t		irq;
	u32_t		__padding[7];
};

/* message format for pci bridge mappings to acpi */
struct acpi_map_bridge_req {
	struct acpi_request_hdr	hdr;
	u32_t	primary_bus;
	u32_t	secondary_bus;
	u32_t	device;
	u32_t	__padding[4];
};

struct acpi_map_bridge_resp {
	endpoint_t 	m_source; /* message header */
	int		err;
	u32_t		__padding[7];
};

int acpi_init(void);
int acpi_get_irq(unsigned bus, unsigned dev, unsigned pin);
void acpi_map_bridge(unsigned int pbnr, unsigned int dev, unsigned int sbnr);
