#ifndef _XHCI_H
#define _XHCI_H

/*
 * Definitions of the eXtensible Host Controller Interface (xHCI 1.2) and of
 * USB 2.0 that the xhci driver uses. <minix/usb_ch9.h> has the standard
 * requests and descriptors.
 */

#include <minix/usb_ch9.h>

/* Capability registers. */
#define XHCI_CAPLENGTH		0x00	/* 8 bits */
#define XHCI_HCSPARAMS1		0x04
#define  XHCI_HCS1_SLOTS(v)	((v) & 0xff)
#define  XHCI_HCS1_PORTS(v)	(((v) >> 24) & 0xff)
#define XHCI_HCSPARAMS2		0x08
#define  XHCI_HCS2_SPB(v)	((((v) >> 21) & 0x1f) << 5 | (((v) >> 27) & 0x1f))
#define XHCI_HCCPARAMS1		0x10
#define  XHCI_HCC_AC64		0x00000001	/* 64-bit addresses */
#define  XHCI_HCC_CSZ		0x00000004	/* 64-byte contexts */
#define  XHCI_HCC_XECP(v)	(((v) >> 16) & 0xffff)	/* in dwords */
#define XHCI_DBOFF		0x14
#define XHCI_RTSOFF		0x18

/* Operational registers (offset CAPLENGTH). */
#define XHCI_USBCMD		0x00
#define  XHCI_CMD_RS		0x00000001	/* run */
#define  XHCI_CMD_HCRST		0x00000002	/* reset */
#define  XHCI_CMD_INTE		0x00000004	/* interrupter enable */
#define XHCI_USBSTS		0x04
#define  XHCI_STS_HCH		0x00000001	/* halted */
#define  XHCI_STS_HSE		0x00000004	/* host system error */
#define  XHCI_STS_EINT		0x00000008	/* event interrupt */
#define  XHCI_STS_PCD		0x00000010	/* port change detect */
#define  XHCI_STS_CNR		0x00000800	/* controller not ready */
#define XHCI_CRCR		0x18	/* 64 bits */
#define  XHCI_CRCR_RCS		0x00000001	/* ring cycle state */
#define XHCI_DCBAAP		0x30	/* 64 bits */
#define XHCI_CONFIG		0x38
#define XHCI_PORTSC(n)		(0x400 + 0x10 * ((n) - 1))	/* n from 1 */
#define  XHCI_PS_CCS		0x00000001	/* device connected */
#define  XHCI_PS_PED		0x00000002	/* port enabled */
#define  XHCI_PS_PR		0x00000010	/* port reset */
#define  XHCI_PS_PP		0x00000200	/* port power */
#define  XHCI_PS_SPEED(v)	(((v) >> 10) & 0xf)
#define  XHCI_PS_CSC		0x00020000	/* connect status change */
#define  XHCI_PS_PRC		0x00200000	/* port reset change */
#define  XHCI_PS_CHANGES	0x00fe0000	/* all change bits (RW1C) */
/* The bits that keep their value when they are written back. */
#define  XHCI_PS_KEEP		0x4e003fe9

/* Runtime registers of interrupter 0 (offset RTSOFF). */
#define XHCI_IMAN		0x20
#define  XHCI_IMAN_IP		0x00000001	/* interrupt pending */
#define  XHCI_IMAN_IE		0x00000002	/* interrupt enable */
#define XHCI_IMOD		0x24
#define XHCI_ERSTSZ		0x28
#define XHCI_ERSTBA		0x30	/* 64 bits */
#define XHCI_ERDP		0x38	/* 64 bits */
#define  XHCI_ERDP_EHB		0x00000008	/* event handler busy */

/* Extended capabilities. */
#define XHCI_XCAP_ID(v)		((v) & 0xff)
#define XHCI_XCAP_NEXT(v)	(((v) >> 8) & 0xff)	/* in dwords */
#define XHCI_XCAP_LEGACY	1
#define  XHCI_LEGACY_BIOS_OWNED	0x00010000
#define  XHCI_LEGACY_OS_OWNED	0x01000000

/* Speeds in PORTSC and in the slot context. */
#define USB_SPEED_FULL		1
#define USB_SPEED_LOW		2
#define USB_SPEED_HIGH		3
#define USB_SPEED_SUPER		4

/* Transfer request block. */
struct xhci_trb {
	u64_t param;
	u32_t status;
	u32_t control;
};

#define TRB_CYCLE		0x00000001
#define TRB_TC			0x00000002	/* link: toggle cycle */
#define TRB_ISP			0x00000004	/* interrupt on short packet */
#define TRB_IOC			0x00000020	/* interrupt on completion */
#define TRB_IDT			0x00000040	/* immediate data */
#define TRB_DIR_IN		0x00010000	/* data and status stages */
#define TRB_TYPE(t)		((u32_t)(t) << 10)
#define TRB_GET_TYPE(c)		(((c) >> 10) & 0x3f)
#define TRB_SLOT(s)		((u32_t)(s) << 24)
#define TRB_GET_SLOT(c)		(((c) >> 24) & 0xff)
#define TRB_EP(e)		((u32_t)(e) << 16)
#define TRB_GET_EP(c)		(((c) >> 16) & 0x1f)
#define TRB_GET_CC(s)		(((s) >> 24) & 0xff)
#define TRB_GET_LEN(s)		((s) & 0xffffff)
#define TRB_TRT_IN		0x00030000	/* setup: IN data stage */
#define TRB_TRT_OUT		0x00020000	/* setup: OUT data stage */

#define TRB_NORMAL		1
#define TRB_SETUP		2
#define TRB_DATA		3
#define TRB_STATUS		4
#define TRB_LINK		6
#define TRB_ENABLE_SLOT		9
#define TRB_DISABLE_SLOT	10
#define TRB_ADDRESS_DEVICE	11
#define TRB_CONFIGURE_EP	12
#define TRB_EVALUATE_CONTEXT	13
#define TRB_RESET_EP		14
#define TRB_STOP_EP		15
#define TRB_SET_TR_DEQ		16
#define TRB_EV_TRANSFER		32
#define TRB_EV_COMMAND		33
#define TRB_EV_PORT		34

/* Completion codes. */
#define CC_SUCCESS		1
#define CC_STALL		6
#define CC_SHORT_PACKET		13

/* Event ring segment table entry. */
struct xhci_erst {
	u64_t base;
	u32_t size;
	u32_t rsvd;
};

/* Fields of the slot context and the endpoint context (dword, value). */
#define SLOT_ENTRIES(n)		((u32_t)(n) << 27)
#define SLOT_SPEED(s)		((u32_t)(s) << 20)
#define SLOT_ROOT_PORT(p)	((u32_t)(p) << 16)
#define EP_INTERVAL(i)		((u32_t)(i) << 16)
#define EP_CERR(n)		((u32_t)(n) << 1)
#define EP_TYPE(t)		((u32_t)(t) << 3)
#define EP_MPS(m)		((u32_t)(m) << 16)
#define EP_TYPE_BULK_OUT	2
#define EP_TYPE_INT_OUT		3
#define EP_TYPE_CONTROL		4
#define EP_TYPE_BULK_IN		6
#define EP_TYPE_INT_IN		7

/* USB 2.0 requests and descriptors. */
struct usb_setup {
	u8_t bmRequestType;
	u8_t bRequest;
	u16_t wValue;
	u16_t wIndex;
	u16_t wLength;
} __packed;

#define UR_HID_SET_REPORT	9
#define UR_HID_SET_IDLE		10
#define UR_HID_SET_PROTOCOL	11

#define UDESC_HID		0x21
#define UDESC_HID_REPORT	0x22

#define UICLASS_HID		3
#define UISUBCLASS_BOOT		1
#define UIPROTO_KEYBOARD	1

struct usb_device_desc {
	u8_t bLength;
	u8_t bDescriptorType;
	u16_t bcdUSB;
	u8_t bDeviceClass;
	u8_t bDeviceSubClass;
	u8_t bDeviceProtocol;
	u8_t bMaxPacketSize0;
	u16_t idVendor;
	u16_t idProduct;
	u16_t bcdDevice;
	u8_t iManufacturer;
	u8_t iProduct;
	u8_t iSerialNumber;
	u8_t bNumConfigurations;
} __packed;

#endif /* !_XHCI_H */
