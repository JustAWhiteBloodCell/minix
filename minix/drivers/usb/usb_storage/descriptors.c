/*
 * The bulk endpoints of a mass storage interface, from the configuration
 * descriptor of a USB device
 */

#include <ddekit/usb.h>

#include <minix/usb_ch9.h>		/* descriptor structures */

#include "common.h"
#include "descriptors.h"


static int mass_storage_parse_endpoint(usb_descriptor_t *, urb_ep_config *,
					urb_ep_config *);


/*===========================================================================*
 *    mass_storage_parse_endpoint                                            *
 *===========================================================================*/
static int
mass_storage_parse_endpoint(usb_descriptor_t * cur_desc,
			urb_ep_config * ep_in, urb_ep_config * ep_out)
{
	usb_endpoint_descriptor_t * ep_desc;

	urb_ep_config * this_ep;

	MASS_DEBUG_DUMP;

	ep_desc = (usb_endpoint_descriptor_t *)cur_desc;

	/* Only bulk with no other attributes are important */
	if (UE_BULK == ep_desc->bmAttributes) {

		/* Check for direction */
		if (UE_DIR_IN == UE_GET_DIR(ep_desc->bEndpointAddress)) {

			this_ep = ep_in;
			this_ep->direction = DDEKIT_USB_IN;

		} else {

			this_ep = ep_out;
			this_ep->direction = DDEKIT_USB_OUT;
		}

		/* Check if it was set before */
		if (URB_INVALID_EP != this_ep->ep_num) {
			MASS_MSG("BULK EP already set");
			return EXIT_FAILURE;
		}

		/* Assign rest */
		this_ep->ep_num = UE_GET_ADDR(ep_desc->bEndpointAddress);
		this_ep->type = DDEKIT_USB_TRANSFER_BLK;
		this_ep->max_packet_size = UGETW(ep_desc->wMaxPacketSize);
		this_ep->interval = ep_desc->bInterval;
	}

	/* EP type other than bulk, is also correct,
	 * just no parsing is performed */
	return EXIT_SUCCESS;
}

/*===========================================================================*
 *    mass_storage_parse_descriptors                                         *
 *===========================================================================*/
/*
 * Find the bulk IN and the bulk OUT endpoint of the first mass storage
 * interface (SCSI, bulk-only) of the interfaces in the bitmap 'interfaces'.
 * The driver can get more interfaces of the device than the mass storage
 * interface (all the interfaces that the xhci driver does not serve itself),
 * and some of them can have bulk endpoints too: for example the vendor
 * interface of a JetKVM beside its virtual disk.
 */
int
mass_storage_parse_descriptors(char * desc_buf, unsigned int buf_len,
				unsigned int interfaces,
				urb_ep_config * ep_in, urb_ep_config * ep_out)
{
	/* Currently parsed, descriptors */
	usb_descriptor_t * cur_desc;
	usb_interface_descriptor_t * ifc_desc;

	/* Byte counter for descriptor parsing */
	unsigned int cur_byte;

	/* Non zero if recently parsed interface is valid for this device */
	int valid_interface;

	MASS_DEBUG_DUMP;

	/* Parse descriptors to get endpoints */
	ep_in->ep_num = URB_INVALID_EP;
	ep_out->ep_num = URB_INVALID_EP;
	valid_interface = 0;
	cur_byte = 0;

	while (cur_byte < buf_len) {

		/* Map descriptor to buffer */
		/* Structure is packed so alignment should not matter */
		cur_desc = (usb_descriptor_t *)&(desc_buf[cur_byte]);

		/* Check this so we won't be reading
		 * memory outside the buffer */
		if ((cur_desc->bLength > 3) &&
			(cur_byte + cur_desc->bLength <= buf_len)) {

			/* Parse based on descriptor type */
			switch (cur_desc->bDescriptorType) {

				case UDESC_CONFIG: {
					if (USB_CONFIG_DESCRIPTOR_SIZE !=
						cur_desc->bLength) {
						MASS_MSG("Wrong configuration"
							" descriptor length");
						return EXIT_FAILURE;
					}
					break;
				}

				case UDESC_STRING:
					break;

				case UDESC_INTERFACE: {
					ifc_desc =
					 (usb_interface_descriptor_t *)cur_desc;

					if (USB_INTERFACE_DESCRIPTOR_SIZE !=
						cur_desc->bLength) {
						MASS_MSG("Wrong interface"
							" descriptor length");
						return EXIT_FAILURE;
					}

					/* Use the endpoints of the first mass
					 * storage interface of the driver */
					valid_interface =
					    ifc_desc->bInterfaceNumber < 32 &&
					    ((1U << ifc_desc->bInterfaceNumber)
					    & interfaces) &&
					    0 == ifc_desc->bAlternateSetting &&
					    MASS_IFACE_CLASS ==
					    ifc_desc->bInterfaceClass &&
					    MASS_IFACE_SUBCLASS ==
					    ifc_desc->bInterfaceSubClass &&
					    MASS_IFACE_PROTOCOL ==
					    ifc_desc->bInterfaceProtocol &&
					    URB_INVALID_EP == ep_in->ep_num &&
					    URB_INVALID_EP == ep_out->ep_num;

					break;
				}

				case UDESC_ENDPOINT: {
					if (USB_ENDPOINT_DESCRIPTOR_SIZE !=
						cur_desc->bLength) {
						MASS_MSG("Wrong endpoint"
							" descriptor length");
						return EXIT_FAILURE;
					}

					/* Previous interface was,
					 * what we were looking for */
					if (valid_interface) {
						if (EXIT_SUCCESS !=
						    mass_storage_parse_endpoint(
						    cur_desc, ep_in, ep_out))
							return EXIT_FAILURE;

					}

					break;
				}

				default:
					/* Class descriptors, and the endpoint
					 * companions of USB 3 devices: the
					 * driver does not use them */
					break;
			}

		} else {
			MASS_MSG("Invalid descriptor length");
			return EXIT_FAILURE;
		}

		/* Get next descriptor */
		cur_byte += cur_desc->bLength;
	}

	/* Total length should match sum of all descriptors' lengths... */
	if (cur_byte > buf_len)
		return EXIT_FAILURE;

	/* ...and descriptors should be valid */
	if ((URB_INVALID_EP == ep_in->ep_num) ||
		(URB_INVALID_EP == ep_out->ep_num)) {
		MASS_MSG("Valid bulk endpoints not found");
		return EXIT_FAILURE;
	}

	return EXIT_SUCCESS;
}
