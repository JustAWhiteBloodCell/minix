/*
 * Check that usb_storage takes the bulk endpoints of the mass storage
 * interface only.
 *
 * Root cause: the xhci driver gives usb_storage all the interfaces of a
 * device that it does not serve itself. The descriptor parser of
 * usb_storage took the endpoints of each interface in that bitmap. The
 * JetKVM has a vendor interface with two bulk endpoints before its mass
 * storage interface: the parser found a second bulk IN endpoint ("BULK EP
 * already set"), and the driver did not start the virtual disk.
 *
 * Build: cc -I. -o usb_storage_desc usb_storage_desc.c descriptors.c
 * (descriptors.c, descriptors.h, common.h and urb_helper.h come from
 * minix/drivers/usb/usb_storage).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "descriptors.h"

static int failures;

#define CONFIG(total, nifaces)	9, 0x02, (total) & 0xff, (total) >> 8, \
				(nifaces), 1, 0, 0x80, 50
#define IFACE(num, alt, neps, cls, sub, proto) \
				9, 0x04, (num), (alt), (neps), (cls), (sub), \
				(proto), 0
#define EP(addr, attr, size)	7, 0x05, (addr), (attr), (size) & 0xff, \
				(size) >> 8, 0
#define SS_COMPANION		6, 0x30, 0, 0, 0, 0

/* A JetKVM: a vendor interface with bulk endpoints, then mass storage */
static unsigned char jetkvm[] = {
	CONFIG(9 + 2 * (9 + 7 + 7), 2),
	IFACE(0, 0, 2, 0xff, 0x42, 0x01),
	EP(0x81, 0x02, 512), EP(0x01, 0x02, 512),
	IFACE(1, 0, 2, 0x08, 0x06, 0x50),
	EP(0x82, 0x02, 512), EP(0x02, 0x02, 512),
};

/* A USB 3 stick: one mass storage interface, with endpoint companions */
static unsigned char stick[] = {
	CONFIG(9 + 9 + 2 * (7 + 6), 1),
	IFACE(0, 0, 2, 0x08, 0x06, 0x50),
	EP(0x81, 0x02, 1024), SS_COMPANION,
	EP(0x02, 0x02, 1024), SS_COMPANION,
};

/* Mass storage first, then a second interface with bulk endpoints */
static unsigned char msc_first[] = {
	CONFIG(9 + 2 * (9 + 7 + 7), 2),
	IFACE(0, 0, 2, 0x08, 0x06, 0x50),
	EP(0x83, 0x02, 512), EP(0x04, 0x02, 512),
	IFACE(1, 0, 2, 0xff, 0xff, 0xff),
	EP(0x85, 0x02, 512), EP(0x06, 0x02, 512),
};

/* A vendor interface only: no mass storage */
static unsigned char vendor_only[] = {
	CONFIG(9 + 9 + 7 + 7, 1),
	IFACE(0, 0, 2, 0xff, 0x42, 0x01),
	EP(0x81, 0x02, 512), EP(0x01, 0x02, 512),
};

static void
check(const char *name, unsigned char *desc, unsigned int len,
	unsigned int interfaces, int ok, int in, int out, int size)
{
	urb_ep_config ep_in, ep_out;
	int r;

	memset(&ep_in, 0, sizeof(ep_in));
	memset(&ep_out, 0, sizeof(ep_out));
	r = mass_storage_parse_descriptors((char *)desc, len, interfaces,
	    &ep_in, &ep_out);
	if ((r == EXIT_SUCCESS) != ok) {
		printf("FAIL: %s: result %d, expected %s\n", name, r,
		    ok ? "success" : "failure");
		failures++;
		return;
	}
	if (!ok) {
		printf("PASS: %s: no endpoints\n", name);
		return;
	}
	if (ep_in.ep_num != in || ep_out.ep_num != out ||
	    ep_in.max_packet_size != size ||
	    ep_out.max_packet_size != size) {
		printf("FAIL: %s: IN %d OUT %d (size %d, %d), expected IN %d "
		    "OUT %d (size %d)\n", name, ep_in.ep_num, ep_out.ep_num,
		    ep_in.max_packet_size, ep_out.max_packet_size, in, out,
		    size);
		failures++;
		return;
	}
	printf("PASS: %s: IN %d OUT %d\n", name, in, out);
}

int
main(void)
{
	check("JetKVM, both interfaces", jetkvm, sizeof(jetkvm), 0x3,
	    1, 2, 2, 512);
	check("JetKVM, mass storage interface", jetkvm, sizeof(jetkvm), 0x2,
	    1, 2, 2, 512);
	check("JetKVM, vendor interface", jetkvm, sizeof(jetkvm), 0x1,
	    0, 0, 0, 0);
	check("USB 3 stick", stick, sizeof(stick), 0x1, 1, 1, 2, 1024);
	check("mass storage first", msc_first, sizeof(msc_first), 0x3,
	    1, 3, 4, 512);
	check("vendor interface only", vendor_only, sizeof(vendor_only), 0x1,
	    0, 0, 0, 0);
	return failures != 0;
}
