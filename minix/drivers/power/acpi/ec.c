/*
 * The ACPI embedded controller (EC), device PNP0C09.
 *
 * On laptops, the AML methods of the battery (_BST, _BIF) read fields of
 * an operation region of the space EmbeddedControl. ACPICA has no handler
 * for this space: the OS must supply it. This file finds the EC device,
 * gets its two I/O ports from _CRS (data port first, command and status
 * port second), and installs an address space handler that does the
 * transactions of the ACPI specification ("Embedded Controller Interface")
 * with polling. The EC interrupt (GPE) and the query events (_Qxx) are not
 * used: a battery read polls the status port, which is sufficient for a
 * few bytes.
 */
#include <minix/driver.h>
#include <acpi.h>

#include "power.h"

/* The bits of the EC status register. */
#define EC_STAT_OBF	0x01	/* output buffer full: data for the host */
#define EC_STAT_IBF	0x02	/* input buffer full: the EC did not read */

/* The commands of the EC. */
#define EC_CMD_READ	0x80
#define EC_CMD_WRITE	0x81

/* A transaction step waits for at most EC_TIMEOUT_US microseconds. */
#define EC_TIMEOUT_US	500000
#define EC_POLL_US	10

/* The global lock of ACPI waits for at most this time (milliseconds). */
#define EC_GLK_TIMEOUT	500

struct ec {
	ACPI_HANDLE handle;
	ACPI_IO_ADDRESS data_port;
	ACPI_IO_ADDRESS cmd_port;
	int nports;
	int glk;		/* _GLK: use the global lock of ACPI */
};

static struct ec ec;

static u8_t ec_status(void)
{
	u32_t v;

	sys_inb(ec.cmd_port, &v);
	return v;
}

/* Wait until (status & mask) == want. */
static ACPI_STATUS ec_wait(u8_t mask, u8_t want)
{
	unsigned int t;

	for (t = 0; t < EC_TIMEOUT_US; t += EC_POLL_US) {
		if ((ec_status() & mask) == want)
			return AE_OK;
		micro_delay(EC_POLL_US);
	}
	return AE_TIME;
}

static ACPI_STATUS ec_write_cmd(u8_t cmd)
{
	ACPI_STATUS as;

	if (ACPI_FAILURE(as = ec_wait(EC_STAT_IBF, 0)))
		return as;
	sys_outb(ec.cmd_port, cmd);
	return AE_OK;
}

static ACPI_STATUS ec_write_data(u8_t val)
{
	ACPI_STATUS as;

	if (ACPI_FAILURE(as = ec_wait(EC_STAT_IBF, 0)))
		return as;
	sys_outb(ec.data_port, val);
	return AE_OK;
}

static ACPI_STATUS ec_read_data(u8_t *val)
{
	ACPI_STATUS as;
	u32_t v;

	if (ACPI_FAILURE(as = ec_wait(EC_STAT_OBF, EC_STAT_OBF)))
		return as;
	sys_inb(ec.data_port, &v);
	*val = v;
	return AE_OK;
}

/*
 * Discard a byte that is in the output buffer before a command. The EC
 * puts the number of a query event there when the host does not read it.
 * Without this, the read command takes that byte as its result.
 */
static void ec_drain(void)
{
	u32_t v;

	if (ec_status() & EC_STAT_OBF)
		sys_inb(ec.data_port, &v);
}

static ACPI_STATUS ec_read_byte(u8_t addr, u8_t *val)
{
	ACPI_STATUS as;

	ec_drain();
	if (ACPI_FAILURE(as = ec_write_cmd(EC_CMD_READ)) ||
	    ACPI_FAILURE(as = ec_write_data(addr)))
		return as;
	return ec_read_data(val);
}

static ACPI_STATUS ec_write_byte(u8_t addr, u8_t val)
{
	ACPI_STATUS as;

	ec_drain();
	if (ACPI_FAILURE(as = ec_write_cmd(EC_CMD_WRITE)) ||
	    ACPI_FAILURE(as = ec_write_data(addr)) ||
	    ACPI_FAILURE(as = ec_write_data(val)))
		return as;
	return ec_wait(EC_STAT_IBF, 0);
}

/*
 * The address space handler. A field access of more than 8 bits is a
 * sequence of byte accesses at increasing addresses, low byte first.
 */
static ACPI_STATUS ec_space_handler(UINT32 function,
	ACPI_PHYSICAL_ADDRESS address, UINT32 width, UINT64 *value,
	void *handler_ctx, void *region_ctx)
{
	ACPI_STATUS as = AE_OK;
	UINT32 glk_handle = 0;
	unsigned int i, n;
	u8_t b;

	if (width % 8 != 0 || width == 0 || width > 64 ||
	    address + width / 8 > 0x100)
		return AE_BAD_PARAMETER;
	n = width / 8;

	if (ec.glk) {
		as = AcpiAcquireGlobalLock(EC_GLK_TIMEOUT, &glk_handle);
		if (ACPI_FAILURE(as))
			return as;
	}

	if (function == ACPI_READ)
		*value = 0;
	for (i = 0; i < n && ACPI_SUCCESS(as); i++) {
		if (function == ACPI_READ) {
			as = ec_read_byte(address + i, &b);
			if (ACPI_SUCCESS(as))
				*value |= (UINT64)b << (8 * i);
		} else {
			as = ec_write_byte(address + i,
			    (*value >> (8 * i)) & 0xff);
		}
	}

	if (ec.glk)
		AcpiReleaseGlobalLock(glk_handle);

	if (ACPI_FAILURE(as))
		printf("ACPI: EC %s at 0x%x failed: %s\n",
		    function == ACPI_READ ? "read" : "write",
		    (unsigned int)address, AcpiFormatException(as));
	return as;
}

static ACPI_STATUS ec_get_port(ACPI_RESOURCE *res, void *ctx)
{
	ACPI_IO_ADDRESS port;

	switch (res->Type) {
	case ACPI_RESOURCE_TYPE_IO:
		port = res->Data.Io.Minimum;
		break;
	case ACPI_RESOURCE_TYPE_FIXED_IO:
		port = res->Data.FixedIo.Address;
		break;
	default:
		return AE_OK;
	}

	if (ec.nports == 0)
		ec.data_port = port;
	else if (ec.nports == 1)
		ec.cmd_port = port;
	ec.nports++;
	return AE_OK;
}

static ACPI_STATUS ec_found(ACPI_HANDLE handle, UINT32 level, void *ctx,
	void **retval)
{
	/* Use the first EC. A computer with more than one is rare. */
	*retval = handle;
	return AE_CTRL_TERMINATE;
}

void ec_init(void)
{
	ACPI_HANDLE handle = NULL;
	ACPI_STATUS as;
	ACPI_OBJECT obj;
	ACPI_BUFFER buf;

	as = AcpiGetDevices("PNP0C09", ec_found, NULL, &handle);
	if (ACPI_FAILURE(as) || handle == NULL)
		return;

	ec.handle = handle;
	ec.nports = 0;
	as = AcpiWalkResources(handle, METHOD_NAME__CRS, ec_get_port, NULL);
	if (ACPI_FAILURE(as) || ec.nports < 2) {
		printf("ACPI: EC has no I/O ports in _CRS\n");
		return;
	}

	buf.Length = sizeof(obj);
	buf.Pointer = &obj;
	as = AcpiEvaluateObjectTyped(handle, "_GLK", NULL, &buf,
	    ACPI_TYPE_INTEGER);
	ec.glk = ACPI_SUCCESS(as) && obj.Integer.Value != 0;

	/* ACPICA runs the _REG methods of the EC regions here. */
	as = AcpiInstallAddressSpaceHandler(handle, ACPI_ADR_SPACE_EC,
	    ec_space_handler, NULL, NULL);
	if (ACPI_FAILURE(as)) {
		printf("ACPI: cannot install the EC handler: %s\n",
		    AcpiFormatException(as));
		return;
	}

	printf("ACPI: EC at ports 0x%x, 0x%x%s\n", (unsigned int)ec.data_port,
	    (unsigned int)ec.cmd_port, ec.glk ? ", global lock" : "");
}
