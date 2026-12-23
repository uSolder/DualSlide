/**
 * @file usb_stream.h
 * @brief The stream: interface 1 of the composite device (usb_composite.h).
 *
 * Carries messages between the running game (stream.h) and a computer, and
 * answers the computer's questions about the DualSlide even when no game is
 * running: which firmware it has and which game is running. It also takes
 * firmware updates (firmware_update.h). The protocol is in
 * docs/web-integration.md.
 */

#ifndef USB_STREAM_H
#define USB_STREAM_H

#include "game_file.h"
#include "usb_device.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Version of the stream protocol, reported in GET_INFO. */
#define USB_STREAM_PROTOCOL_VERSION         (1U)

/** Vendor requests to interface 1 (bmRequestType 0xC1 or 0x41, wIndex 1). */
#define USB_STREAM_REQUEST_GET_INFO         (0x10U) /* IN: USB_STREAM_INFO_SIZE bytes */
#define USB_STREAM_REQUEST_SET_HOST_STATE   (0x11U) /* wValue 1: listening, 0: going away */
#define USB_STREAM_REQUEST_UPDATE_BEGIN     (0x12U) /* OUT: 16 bytes, firmware_update.h */
#define USB_STREAM_REQUEST_UPDATE_WRITE     (0x13U) /* OUT: wValue block index, up to 1024 bytes */
#define USB_STREAM_REQUEST_UPDATE_FINISH    (0x14U) /* No data: check, seal, then restart */

/** Bytes of the GET_INFO reply. */
#define USB_STREAM_INFO_SIZE                (112U)

/** Message types the firmware sends; games use STREAM_FIRST_APP_TYPE upwards. */
#define USB_STREAM_TYPE_HELLO               (0x01U) /* A game opened the stream */
#define USB_STREAM_TYPE_GOODBYE             (0x02U) /* The game closed it */

/**
 * @brief Reset the stream. Call before the composite device attaches.
 */
void USBStream_Init(void);

/**
 * @brief The function's callbacks, for the composite device to route
 *        interface 1's requests and endpoint events to.
 */
const USBDevice_ConfigTypeDef *USBStream_GetFunction(void);

/**
 * @brief Move messages along and say HELLO when due. Call every frame.
 */
void USBStream_Process(void);

/**
 * @brief Name the game that is running, or none.
 *
 * Call before the game's Init, so it can open the stream there, and with
 * NULL once it has shut down, which closes the stream.
 *
 * @param Summary The game's summary, or NULL.
 */
void USBStream_SetApplication(const GameFile_SummaryTypeDef *Summary);

/**
 * @brief Report in GET_INFO that the DualSlide is plugged in and off.
 */
void USBStream_SetStandby(bool Standby);

#ifdef __cplusplus
}
#endif

#endif /* USB_STREAM_H */
