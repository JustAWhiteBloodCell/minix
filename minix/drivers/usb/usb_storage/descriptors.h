/*
 * The bulk endpoints of a mass storage interface, from the configuration
 * descriptor of a USB device
 */

#ifndef _DESCRIPTORS_H_
#define _DESCRIPTORS_H_

#include "urb_helper.h"

/* The interface that the driver uses: mass storage, SCSI, bulk-only */
#define MASS_IFACE_CLASS	0x08	/* mass storage */
#define MASS_IFACE_SUBCLASS	0x06	/* SCSI transparent command set */
#define MASS_IFACE_PROTOCOL	0x50	/* bulk-only transport */

int mass_storage_parse_descriptors(char *, unsigned int, unsigned int,
					urb_ep_config *, urb_ep_config *);

#endif /* !_DESCRIPTORS_H_ */
