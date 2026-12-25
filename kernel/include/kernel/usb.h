/*
 * usb.h: USB devices behind an xHCI controller, and the class drivers.
 *
 * drivers/xhci.c finds the controllers, gives each device an address,
 * reads its descriptors and sets its first configuration; then every
 * interface is offered to the class drivers (usb_hid.c for keyboards and
 * mice, usb_storage.c for disks).  A class driver opens the endpoints it
 * needs with usb_open_endpoint() and moves data with usb_control(),
 * usb_bulk() and usb_interrupt_start().
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_USB_H
#define KERNEL_USB_H

#include <kernel/types.h>

/* descriptor types */
#define USB_DT_DEVICE        1
#define USB_DT_CONFIG        2
#define USB_DT_STRING        3
#define USB_DT_INTERFACE     4
#define USB_DT_ENDPOINT      5
#define USB_DT_HID           0x21
#define USB_DT_HUB           0x29
#define USB_DT_SS_HUB        0x2A
#define USB_DT_SS_EP_COMP    0x30

/* standard requests */
#define USB_REQ_GET_STATUS     0
#define USB_REQ_CLEAR_FEATURE  1
#define USB_REQ_SET_FEATURE    3
#define USB_REQ_GET_DESCRIPTOR 6
#define USB_REQ_SET_CONFIG     9
#define USB_REQ_SET_INTERFACE  11

/* bmRequestType */
#define USB_DIR_IN       0x80
#define USB_TYPE_CLASS   0x20
#define USB_RECIP_DEVICE 0x00
#define USB_RECIP_IFACE  0x01
#define USB_RECIP_EP     0x02
#define USB_RECIP_OTHER  0x03

/* speeds, as xHCI numbers them */
#define USB_SPEED_FULL  1
#define USB_SPEED_LOW   2
#define USB_SPEED_HIGH  3
#define USB_SPEED_SUPER 4
#define USB_SPEED_SUPER_PLUS 5

struct usb_endpoint_desc {
    uint8_t bLength, bDescriptorType, bEndpointAddress, bmAttributes;
    uint16_t wMaxPacketSize;
    uint8_t bInterval;
} __attribute__((packed));

struct usb_interface_desc {
    uint8_t bLength, bDescriptorType, bInterfaceNumber, bAlternateSetting, bNumEndpoints;
    uint8_t bInterfaceClass, bInterfaceSubClass, bInterfaceProtocol, iInterface;
} __attribute__((packed));

struct usb_device_desc {
    uint8_t bLength, bDescriptorType;
    uint16_t bcdUSB;
    uint8_t bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    uint16_t idVendor, idProduct, bcdDevice;
    uint8_t iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
} __attribute__((packed));

struct usb_dev;

/* One interface as the class drivers see it: its descriptor, and the
 * descriptors that follow it in the configuration (HID, endpoints). */
struct usb_iface {
    const struct usb_interface_desc *desc;
    const uint8_t *extra;           /* from the interface descriptor to the next one */
    int extra_len;
};

/* Called from the controller's event handling: data is the report. */
typedef void (*usb_intr_fn)(struct usb_dev *d, void *ctx, const uint8_t *data, int len);

/* Who the device is: "1-2" (controller 1, port 2; "1-2.3" behind a hub),
 * vendor and product, its strings, its speed. */
const char *usb_name(const struct usb_dev *d);
const char *usb_product(const struct usb_dev *d);
const struct usb_device_desc *usb_device_desc(const struct usb_dev *d);
int usb_speed(const struct usb_dev *d);
bool usb_gone(const struct usb_dev *d);

/*
 * A control transfer on endpoint 0.  data may be any kernel memory up to
 * 4096 bytes.  Returns the bytes moved, or a negative errno (-EPIPE when
 * the device stalled the request, -ENODEV when it is unplugged).
 */
int usb_control(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index, void *data,
                uint16_t len);

/* Open an endpoint of the current configuration (ss_comp: its SuperSpeed
 * companion descriptor, or NULL). */
int usb_open_endpoint(struct usb_dev *d, const struct usb_endpoint_desc *ep, const uint8_t *ss_comp);

/*
 * A bulk transfer of len bytes (at most 64 KiB) to or from the physical
 * buffer pa, which must not cross a 64 KiB boundary.  *actual gets the
 * bytes moved.  -EPIPE: the endpoint stalled; it is already reset and
 * ready again (and its halt cleared on the device).
 */
int usb_bulk(struct usb_dev *d, uint8_t ep_addr, paddr_t pa, uint32_t len, uint32_t *actual, uint32_t timeout_ms);

/* Keep an interrupt IN endpoint polled: fn gets every report. */
int usb_interrupt_start(struct usb_dev *d, uint8_t ep_addr, uint16_t len, usb_intr_fn fn, void *ctx);

/* class drivers: true when they took the interface */
bool usb_hid_probe(struct usb_dev *d, const struct usb_iface *intf);
bool usb_storage_probe(struct usb_dev *d, const struct usb_iface *intf);
void usb_hid_gone(struct usb_dev *d);
bool usb_pad_probe(struct usb_dev *d, const struct usb_iface *intf);
void usb_pad_gone(struct usb_dev *d);
void usb_storage_gone(struct usb_dev *d);

void xhci_init(void);

#endif
