/**
 * @file usb_composite.h
 * @brief The DualSlide USB device: the DUALSLIDE drive and the stream, together.
 *
 * One USB device with two interfaces, each run by its own function:
 *
 *   0  Mass storage (usb_msc.h): the game disk, endpoints 0x01 and 0x81
 *   1  Vendor-specific (usb_stream.h): the stream, endpoints 0x02 and 0x82
 *
 * This layer owns the descriptors and routes requests and endpoint events to
 * the function they belong to. Its BOS descriptor carries the WebUSB and
 * Microsoft OS 2.0 capabilities: Windows binds WinUSB to the stream
 * interface by itself, so browsers can open it with no driver to install.
 */

#ifndef USB_COMPOSITE_H
#define USB_COMPOSITE_H

#include "firmware_version.h"
#include "usb_msc.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Device identity (pid.codes test IDs; replace with the product's own before release). */
#define USB_COMPOSITE_VENDOR_ID             (0x1209U)
#define USB_COMPOSITE_PRODUCT_ID            (0x0002U)

/**
 * Device release (bcdDevice): the firmware version, so a computer sees it the
 * moment the DualSlide is plugged in, without opening it. WebUSB reports it as
 * deviceVersionMajor, deviceVersionMinor and deviceVersionSubminor: the major
 * version in the high byte, then the minor and patch versions a nibble each.
 * Windows keeps a device's Microsoft OS descriptors by vendor, product and
 * release, so each firmware version also has them read afresh.
 */
#if (FIRMWARE_VERSION_MAJOR > 255U) || (FIRMWARE_VERSION_MINOR > 15U) || (FIRMWARE_VERSION_PATCH > 15U)
#error "bcdDevice holds a major version up to 255, and minor and patch versions up to 15"
#endif
#define USB_COMPOSITE_DEVICE_RELEASE        ((uint16_t)((FIRMWARE_VERSION_MAJOR << 8U) | (FIRMWARE_VERSION_MINOR << 4U) | FIRMWARE_VERSION_PATCH))

#define USB_COMPOSITE_CONFIGURATION_VALUE   (1U)

#define USB_COMPOSITE_MSC_INTERFACE         (0U)
#define USB_COMPOSITE_MSC_ENDPOINT_OUT      (0x01U)
#define USB_COMPOSITE_MSC_ENDPOINT_IN       (0x81U)

#define USB_COMPOSITE_STREAM_INTERFACE      (1U)
#define USB_COMPOSITE_STREAM_ENDPOINT_OUT   (0x02U)
#define USB_COMPOSITE_STREAM_ENDPOINT_IN    (0x82U)

/** Full-speed bulk packet size of every function endpoint. */
#define USB_COMPOSITE_MAX_PACKET_SIZE       (64U)

/** Stream interface class codes, for hosts to find it by. */
#define USB_COMPOSITE_STREAM_CLASS          (0xFFU) /* Vendor-specific */
#define USB_COMPOSITE_STREAM_SUBCLASS       (0x44U) /* 'D' */
#define USB_COMPOSITE_STREAM_PROTOCOL       (0x01U) /* Stream protocol 1 */

/**
 * @brief Prepare both functions and attach to the bus.
 *
 * @param Media The game disk, for the drive. Must remain valid until
 *              USBComposite_Deinit().
 *
 * @return true on success.
 */
bool USBComposite_Init(const USBMSC_MediaTypeDef *Media);

/**
 * @brief Detach from the bus and stop both functions.
 */
void USBComposite_Deinit(void);

#ifdef __cplusplus
}
#endif

#endif /* USB_COMPOSITE_H */
