/**
 * @file usb_stream.c
 * @brief The stream: interface 1 of the composite device.
 *
 * WIRE FORMAT
 *
 *   Both bulk endpoints carry a stream of bytes made of messages, each a
 *   four-byte header then its payload:
 *
 *     byte 0-1  payload size, little-endian, at most STREAM_MESSAGE_MAX_SIZE
 *     byte 2    type
 *     byte 3    0
 *
 *   Messages may span packets and transfers, and one transfer may hold many.
 *   The device ends a transfer that fills its last packet with a zero-length
 *   packet once it has nothing more, so a host read always completes.
 *
 * BUFFERS
 *
 *   Each direction has a ring buffer. The USB interrupt fills the receive
 *   ring and empties the transmit ring; the game, in the main loop, does the
 *   opposite. When the receive ring is full the OUT endpoint is left unarmed,
 *   so the host is NAKed rather than losing data, until the game makes room.
 *
 *   When the host starts or stops listening, both rings are emptied and the
 *   endpoints are reset, so a new host session never sees an old one's bytes.
 *   A flush count lets the main loop notice that happened while it was
 *   taking a message.
 */

#include "usb_stream.h"

#include "asset_library.h"
#include "chip.h"
#include "firmware_update.h"
#include "firmware_version.h"
#include "game_api.h"
#include "game_memory.h"
#include "stream.h"
#include "usb_composite.h"
#include "usb_device.h"

#include "stm32h7xx.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Private configuration                                                      */
/* -------------------------------------------------------------------------- */

#define USB_STREAM_RING_SIZE                (4096U)
#define USB_STREAM_RING_MASK                (USB_STREAM_RING_SIZE - 1U)
#define USB_STREAM_HEADER_SIZE              (4U)
#define USB_STREAM_PACKET_SIZE              (USB_COMPOSITE_MAX_PACKET_SIZE)
#define USB_STREAM_TRANSFER_SIZE            (512U)

#define USB_STREAM_REQUEST_TYPE_MASK        (0x60U)
#define USB_STREAM_REQUEST_TYPE_VENDOR      (0x40U)
#define USB_STREAM_REQUEST_DIRECTION_IN     (0x80U)

#define USB_STREAM_INFO_VERSION             (1U)
#define USB_STREAM_BOARD_REVISION           (1U)

#define USB_STREAM_FLAG_GAME_RUNNING        (0x0001U)
#define USB_STREAM_FLAG_STREAM_OPEN         (0x0002U)
#define USB_STREAM_FLAG_HOST_LISTENING      (0x0004U)
#define USB_STREAM_FLAG_STANDBY             (0x0008U)  /* Plugged in and off: screen dark */

#define USB_STREAM_HELLO_SIZE               (12U + GAME_FILE_IDENTIFIER_SIZE + GAME_FILE_NAME_SIZE)

_Static_assert((USB_STREAM_RING_SIZE & USB_STREAM_RING_MASK) == 0U, "Ring size must be a power of two");
_Static_assert(USB_STREAM_RING_SIZE >= (2U * (USB_STREAM_HEADER_SIZE + STREAM_MESSAGE_MAX_SIZE)), "Ring must hold two whole messages");
_Static_assert((USB_STREAM_TRANSFER_SIZE % USB_STREAM_PACKET_SIZE) == 0U, "Transfers must be whole packets");

/* -------------------------------------------------------------------------- */
/* Private function declarations                                              */
/* -------------------------------------------------------------------------- */

static bool USBStream_SetConfiguration(void *Context, uint8_t ConfigurationValue);
static bool USBStream_SetInterface(void *Context, uint8_t InterfaceNumber, uint8_t AlternateSetting);
static bool USBStream_GetInterface(void *Context, uint8_t InterfaceNumber, uint8_t *AlternateSetting);
static bool USBStream_HandleRequest(void *Context, const USBDevice_SetupPacketTypeDef *Setup, USBDevice_ControlDataTypeDef *Data);
static bool USBStream_HandleControlOut(void *Context, const USBDevice_SetupPacketTypeDef *Setup, const uint8_t *Data, uint16_t Length);
static void USBStream_HandleOutComplete(void *Context, uint8_t EndpointAddress, uint8_t *Data, uint16_t Length);
static void USBStream_HandleInComplete(void *Context, uint8_t EndpointAddress);

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static const USBDevice_ConfigTypeDef USBStream_Function =
{
    .GetDescriptor = NULL,                  /* The composite device owns the descriptors */
    .SetConfiguration = USBStream_SetConfiguration,
    .SetInterface = USBStream_SetInterface,
    .GetInterface = USBStream_GetInterface,
    .HandleRequest = USBStream_HandleRequest,
    .ControlOutComplete = USBStream_HandleControlOut,
    .OutTransferComplete = USBStream_HandleOutComplete,
    .InTransferComplete = USBStream_HandleInComplete,
    .Context = NULL
};

/* Only the processor touches these, so they live in the DTCM. */
static uint8_t USBStream_ReceiveRing[USB_STREAM_RING_SIZE] __attribute__((section(".dtcm")));
static uint8_t USBStream_TransmitRing[USB_STREAM_RING_SIZE] __attribute__((section(".dtcm")));
static uint8_t USBStream_ReceivePacket[USB_STREAM_PACKET_SIZE] __attribute__((section(".dtcm"), aligned(4)));
static uint8_t USBStream_TransmitPacket[USB_STREAM_TRANSFER_SIZE] __attribute__((section(".dtcm"), aligned(4)));
static uint8_t USBStream_Info[USB_STREAM_INFO_SIZE] __attribute__((aligned(4)));
static uint8_t USBStream_ControlBuffer[FIRMWARE_UPDATE_BLOCK_SIZE] __attribute__((section(".dtcm"), aligned(4)));

/* Positions count bytes forever; the mask finds them in the ring. */
static volatile uint32_t USBStream_ReceiveHead;      /* Written by the interrupt */
static volatile uint32_t USBStream_ReceiveTail;      /* Written by the main loop, or a flush */
static volatile uint32_t USBStream_TransmitHead;     /* Written by the main loop */
static volatile uint32_t USBStream_TransmitTail;     /* Written with interrupts masked */
static volatile uint32_t USBStream_FlushCount;

static volatile bool USBStream_Configured;
static volatile bool USBStream_HostListening;
static volatile bool USBStream_ReceiveHeld;          /* A packet waits in ReceivePacket for room */
static volatile uint16_t USBStream_ReceiveHeldLength;
static volatile bool USBStream_TransmitBusy;
static volatile bool USBStream_TransmitEndsFull;     /* The last transfer filled its last packet */
static volatile bool USBStream_HelloDue;

/* Main loop only. */
static bool USBStream_Open;
static bool USBStream_Standby;
static bool USBStream_HasApplication;
static GameFile_SummaryTypeDef USBStream_Application;

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static uint32_t USBStream_EnterCritical(void)
{
    const uint32_t Primask = __get_PRIMASK();

    __disable_irq();

    return Primask;
}

static void USBStream_ExitCritical(uint32_t Primask)
{
    __set_PRIMASK(Primask);
}

static void USBStream_WriteLittleEndian16(uint8_t *Data, uint16_t Value)
{
    Data[0] = (uint8_t)Value;
    Data[1] = (uint8_t)(Value >> 8U);
}

static void USBStream_WriteLittleEndian32(uint8_t *Data, uint32_t Value)
{
    USBStream_WriteLittleEndian16(Data, (uint16_t)Value);
    USBStream_WriteLittleEndian16(&Data[2], (uint16_t)(Value >> 16U));
}

static void USBStream_CopyIn(uint8_t *Ring, uint32_t Position, const uint8_t *Data, uint32_t Size)
{
    const uint32_t Start = Position & USB_STREAM_RING_MASK;
    const uint32_t First = ((USB_STREAM_RING_SIZE - Start) < Size) ? (USB_STREAM_RING_SIZE - Start) : Size;

    memcpy(&Ring[Start], Data, First);
    memcpy(Ring, &Data[First], Size - First);
}

static void USBStream_CopyOut(const uint8_t *Ring, uint32_t Position, uint8_t *Data, uint32_t Size)
{
    const uint32_t Start = Position & USB_STREAM_RING_MASK;
    const uint32_t First = ((USB_STREAM_RING_SIZE - Start) < Size) ? (USB_STREAM_RING_SIZE - Start) : Size;

    memcpy(Data, &Ring[Start], First);
    memcpy(&Data[First], Ring, Size - First);
}

static uint32_t USBStream_ReceiveFree(void)
{
    return USB_STREAM_RING_SIZE - (USBStream_ReceiveHead - USBStream_ReceiveTail);
}

static void USBStream_ArmReceive(void)
{
    (void)USBDevice_Receive(USB_COMPOSITE_STREAM_ENDPOINT_OUT, USBStream_ReceivePacket, USB_STREAM_PACKET_SIZE);
}

/* Starts the next IN transfer. Called with interrupts masked, or from the USB interrupt. */
static void USBStream_StartTransmit(void)
{
    const uint32_t Waiting = USBStream_TransmitHead - USBStream_TransmitTail;
    uint32_t Count = (Waiting > USB_STREAM_TRANSFER_SIZE) ? USB_STREAM_TRANSFER_SIZE : Waiting;

    if(USBStream_TransmitBusy || !USBStream_Configured || !USBStream_HostListening)
    {
        return;
    }

    if(Count != 0U)
    {
        USBStream_CopyOut(USBStream_TransmitRing, USBStream_TransmitTail, USBStream_TransmitPacket, Count);

        if(USBDevice_Transmit(USB_COMPOSITE_STREAM_ENDPOINT_IN, USBStream_TransmitPacket, (uint16_t)Count))
        {
            USBStream_TransmitTail += Count;
            USBStream_TransmitBusy = true;
            USBStream_TransmitEndsFull = (Count % USB_STREAM_PACKET_SIZE) == 0U;
        }
    }
    else if(USBStream_TransmitEndsFull)
    {
        /* End the host's read: it cannot tell a full packet from more to come. */
        if(USBDevice_Transmit(USB_COMPOSITE_STREAM_ENDPOINT_IN, USBStream_TransmitPacket, 0U))
        {
            USBStream_TransmitBusy = true;
            USBStream_TransmitEndsFull = false;
        }
    }
}

static void USBStream_KickTransmit(void)
{
    const uint32_t Primask = USBStream_EnterCritical();

    USBStream_StartTransmit();
    USBStream_ExitCritical(Primask);
}

/* Moves a held packet into the receive ring once it fits, and listens again. */
static void USBStream_ReleaseHeldPacket(void)
{
    const uint32_t Primask = USBStream_EnterCritical();

    if(USBStream_ReceiveHeld && (USBStream_ReceiveFree() >= USBStream_ReceiveHeldLength))
    {
        USBStream_CopyIn(USBStream_ReceiveRing, USBStream_ReceiveHead, USBStream_ReceivePacket, USBStream_ReceiveHeldLength);
        USBStream_ReceiveHead += USBStream_ReceiveHeldLength;
        USBStream_ReceiveHeld = false;
        USBStream_ArmReceive();
    }

    USBStream_ExitCritical(Primask);
}

/* Empties both rings. Called with interrupts masked, or from the USB interrupt. */
static void USBStream_Flush(void)
{
    USBStream_ReceiveTail = USBStream_ReceiveHead;
    USBStream_TransmitTail = USBStream_TransmitHead;
    USBStream_TransmitEndsFull = false;
    USBStream_FlushCount++;
}

/* Abandons transfers in flight and starts the endpoints afresh. From the USB interrupt. */
static void USBStream_ResetEndpoints(void)
{
    USBDevice_CloseEndpoint(USB_COMPOSITE_STREAM_ENDPOINT_OUT);
    USBDevice_CloseEndpoint(USB_COMPOSITE_STREAM_ENDPOINT_IN);
    USBStream_TransmitBusy = false;
    USBStream_ReceiveHeld = false;
    USBStream_Flush();

    if(USBStream_Configured)
    {
        if(!USBDevice_OpenEndpoint(USB_COMPOSITE_STREAM_ENDPOINT_OUT, USB_DEVICE_ENDPOINT_BULK, USB_STREAM_PACKET_SIZE) ||
           !USBDevice_OpenEndpoint(USB_COMPOSITE_STREAM_ENDPOINT_IN, USB_DEVICE_ENDPOINT_BULK, USB_STREAM_PACKET_SIZE))
        {
            USBStream_Configured = false;
            return;
        }

        USBStream_ArmReceive();
    }
}

/* Queues a whole message, or nothing. Main loop only. */
static bool USBStream_Queue(uint8_t Type, const void *Data, uint32_t Size)
{
    uint8_t Header[USB_STREAM_HEADER_SIZE];
    const uint32_t Head = USBStream_TransmitHead;

    if((Size > STREAM_MESSAGE_MAX_SIZE) || ((Data == NULL) && (Size != 0U)) ||
       ((USB_STREAM_RING_SIZE - (Head - USBStream_TransmitTail)) < (USB_STREAM_HEADER_SIZE + Size)))
    {
        return false;
    }

    USBStream_WriteLittleEndian16(Header, (uint16_t)Size);
    Header[2] = Type;
    Header[3] = 0U;

    USBStream_CopyIn(USBStream_TransmitRing, Head, Header, sizeof(Header));
    USBStream_CopyIn(USBStream_TransmitRing, Head + sizeof(Header), Data, Size);

    /* The bytes are in place before the interrupt can see them. */
    __DMB();
    USBStream_TransmitHead = Head + sizeof(Header) + Size;

    USBStream_KickTransmit();
    return true;
}

static void USBStream_SendHello(void)
{
    uint8_t Hello[USB_STREAM_HELLO_SIZE];
    const GameFile_VersionTypeDef *Version = &USBStream_Application.Header.GameVersion;

    memset(Hello, 0, sizeof(Hello));
    Hello[0] = USB_STREAM_PROTOCOL_VERSION;
    USBStream_WriteLittleEndian16(&Hello[4], Version->Major);
    USBStream_WriteLittleEndian16(&Hello[6], Version->Minor);
    USBStream_WriteLittleEndian16(&Hello[8], Version->Patch);
    memcpy(&Hello[12], USBStream_Application.Info.Identifier, GAME_FILE_IDENTIFIER_SIZE);
    memcpy(&Hello[12 + GAME_FILE_IDENTIFIER_SIZE], USBStream_Application.Info.Name, GAME_FILE_NAME_SIZE);

    USBStream_HelloDue = !USBStream_Queue(USB_STREAM_TYPE_HELLO, Hello, sizeof(Hello));
}

static void USBStream_BuildInfo(void)
{
    uint16_t Flags = 0U;

    memset(USBStream_Info, 0, sizeof(USBStream_Info));

    if(USBStream_HasApplication)
    {
        Flags |= USB_STREAM_FLAG_GAME_RUNNING;
        memcpy(&USBStream_Info[24], USBStream_Application.Info.Identifier, GAME_FILE_IDENTIFIER_SIZE);
        memcpy(&USBStream_Info[72], USBStream_Application.Info.Name, GAME_FILE_NAME_SIZE);
    }

    if(USBStream_Open)
    {
        Flags |= USB_STREAM_FLAG_STREAM_OPEN;
    }

    if(USBStream_Standby)
    {
        Flags |= USB_STREAM_FLAG_STANDBY;
    }

    if(USBStream_HostListening)
    {
        Flags |= USB_STREAM_FLAG_HOST_LISTENING;
    }

    USBStream_Info[0] = USB_STREAM_INFO_VERSION;
    USBStream_Info[1] = USB_STREAM_INFO_SIZE;
    USBStream_WriteLittleEndian16(&USBStream_Info[2], USB_STREAM_PROTOCOL_VERSION);
    USBStream_WriteLittleEndian16(&USBStream_Info[4], Flags);
    USBStream_WriteLittleEndian16(&USBStream_Info[6], FIRMWARE_VERSION_MAJOR);
    USBStream_WriteLittleEndian16(&USBStream_Info[8], FIRMWARE_VERSION_MINOR);
    USBStream_WriteLittleEndian16(&USBStream_Info[10], FIRMWARE_VERSION_PATCH);
    USBStream_WriteLittleEndian16(&USBStream_Info[12], GAME_API_VERSION_MAJOR);
    USBStream_WriteLittleEndian16(&USBStream_Info[14], GAME_API_VERSION_MINOR);
    USBStream_WriteLittleEndian32(&USBStream_Info[16], Chip_GetSerialNumber());
    USBStream_WriteLittleEndian16(&USBStream_Info[20], STREAM_MESSAGE_MAX_SIZE);
    USBStream_WriteLittleEndian16(&USBStream_Info[22], USB_STREAM_BOARD_REVISION);
    USBStream_WriteLittleEndian32(&USBStream_Info[104], GameMemory_GetSize());
    USBStream_WriteLittleEndian32(&USBStream_Info[108], AssetLibrary_GetMemorySize());
}

/* -------------------------------------------------------------------------- */
/* USB function callbacks (USB interrupt)                                     */
/* -------------------------------------------------------------------------- */

static bool USBStream_SetConfiguration(void *Context, uint8_t ConfigurationValue)
{
    (void)Context;

    USBStream_Configured = ConfigurationValue == USB_COMPOSITE_CONFIGURATION_VALUE;
    USBStream_HostListening = false;
    USBStream_ResetEndpoints();

    return (ConfigurationValue == 0U) || USBStream_Configured;
}

static bool USBStream_SetInterface(void *Context, uint8_t InterfaceNumber, uint8_t AlternateSetting)
{
    (void)Context;

    return (InterfaceNumber == USB_COMPOSITE_STREAM_INTERFACE) && (AlternateSetting == 0U);
}

static bool USBStream_GetInterface(void *Context, uint8_t InterfaceNumber, uint8_t *AlternateSetting)
{
    (void)Context;

    if(InterfaceNumber != USB_COMPOSITE_STREAM_INTERFACE)
    {
        return false;
    }

    *AlternateSetting = 0U;
    return true;
}

static bool USBStream_HandleRequest(void *Context, const USBDevice_SetupPacketTypeDef *Setup, USBDevice_ControlDataTypeDef *Data)
{
    const bool DirectionIn = (Setup->RequestType & USB_STREAM_REQUEST_DIRECTION_IN) != 0U;

    (void)Context;

    if(((Setup->RequestType & USB_STREAM_REQUEST_TYPE_MASK) != USB_STREAM_REQUEST_TYPE_VENDOR) ||
       ((Setup->Index & 0xFFU) != USB_COMPOSITE_STREAM_INTERFACE) || !USBStream_Configured)
    {
        return false;
    }

    switch(Setup->Request)
    {
        case USB_STREAM_REQUEST_GET_INFO:
            if(!DirectionIn)
            {
                return false;
            }

            USBStream_BuildInfo();
            Data->InData = USBStream_Info;
            Data->InLength = USB_STREAM_INFO_SIZE;
            return true;

        case USB_STREAM_REQUEST_SET_HOST_STATE:
            if(DirectionIn || (Setup->Length != 0U) || (Setup->Value > 1U))
            {
                return false;
            }

            /* Either way, a fresh start: no bytes from an earlier session. */
            USBStream_HostListening = false;
            USBStream_ResetEndpoints();
            USBStream_HostListening = Setup->Value == 1U;
            USBStream_HelloDue = USBStream_HostListening;
            return true;

        /* A firmware update (firmware_update.h): the data arrives in USBStream_HandleControlOut(). */
        case USB_STREAM_REQUEST_UPDATE_BEGIN:
            if(DirectionIn || (Setup->Length != FIRMWARE_UPDATE_BEGIN_SIZE))
            {
                return false;
            }

            Data->OutData = USBStream_ControlBuffer;
            return true;

        case USB_STREAM_REQUEST_UPDATE_WRITE:
            if(DirectionIn || (Setup->Length == 0U) || (Setup->Length > FIRMWARE_UPDATE_BLOCK_SIZE))
            {
                return false;
            }

            Data->OutData = USBStream_ControlBuffer;
            return true;

        case USB_STREAM_REQUEST_UPDATE_FINISH:
            return !DirectionIn && (Setup->Length == 0U) && FirmwareUpdate_Finish();

        default:
            return false;
    }
}

static bool USBStream_HandleControlOut(void *Context, const USBDevice_SetupPacketTypeDef *Setup, const uint8_t *Data, uint16_t Length)
{
    (void)Context;
    (void)Data;                             /* Always USBStream_ControlBuffer, which a short block is padded in */

    switch(Setup->Request)
    {
        case USB_STREAM_REQUEST_UPDATE_BEGIN:
            return FirmwareUpdate_Begin(USBStream_ControlBuffer, Length);

        case USB_STREAM_REQUEST_UPDATE_WRITE:
            return FirmwareUpdate_Write(Setup->Value, USBStream_ControlBuffer, Length);

        default:
            return false;
    }
}

static void USBStream_HandleOutComplete(void *Context, uint8_t EndpointAddress, uint8_t *Data, uint16_t Length)
{
    (void)Context;
    (void)Data;

    if(EndpointAddress != USB_COMPOSITE_STREAM_ENDPOINT_OUT)
    {
        return;
    }

    /* With no game listening, the host's messages have nowhere to go. */
    if(!USBStream_Open || (Length == 0U))
    {
        USBStream_ArmReceive();
        return;
    }

    if(USBStream_ReceiveFree() < Length)
    {
        USBStream_ReceiveHeldLength = Length;
        USBStream_ReceiveHeld = true;
        return;
    }

    USBStream_CopyIn(USBStream_ReceiveRing, USBStream_ReceiveHead, USBStream_ReceivePacket, Length);
    USBStream_ReceiveHead += Length;
    USBStream_ArmReceive();
}

static void USBStream_HandleInComplete(void *Context, uint8_t EndpointAddress)
{
    (void)Context;

    if(EndpointAddress != USB_COMPOSITE_STREAM_ENDPOINT_IN)
    {
        return;
    }

    USBStream_TransmitBusy = false;
    USBStream_StartTransmit();
}

/* -------------------------------------------------------------------------- */
/* Firmware functions (usb_stream.h)                                          */
/* -------------------------------------------------------------------------- */

void USBStream_Init(void)
{
    USBStream_ReceiveHead = 0U;
    USBStream_ReceiveTail = 0U;
    USBStream_TransmitHead = 0U;
    USBStream_TransmitTail = 0U;
    USBStream_FlushCount = 0U;
    USBStream_Configured = false;
    USBStream_HostListening = false;
    USBStream_ReceiveHeld = false;
    USBStream_TransmitBusy = false;
    USBStream_TransmitEndsFull = false;
    USBStream_HelloDue = false;
    USBStream_Open = false;
    USBStream_HasApplication = false;
}

const USBDevice_ConfigTypeDef *USBStream_GetFunction(void)
{
    return &USBStream_Function;
}

void USBStream_Process(void)
{
    if(USBStream_Open && USBStream_HelloDue && USBStream_HostListening)
    {
        USBStream_SendHello();
    }

    USBStream_ReleaseHeldPacket();
    USBStream_KickTransmit();
}

void USBStream_SetStandby(bool Standby)
{
    USBStream_Standby = Standby;
}

void USBStream_SetApplication(const GameFile_SummaryTypeDef *Summary)
{
    if(Summary == NULL)
    {
        Stream_Close();
        USBStream_HasApplication = false;
        return;
    }

    USBStream_Application = *Summary;
    USBStream_HasApplication = true;
}

/* -------------------------------------------------------------------------- */
/* Game-facing functions (stream.h)                                           */
/* -------------------------------------------------------------------------- */

bool Stream_Open(void)
{
    uint32_t Primask;

    if(!USBStream_HasApplication)
    {
        return false;
    }

    Primask = USBStream_EnterCritical();
    USBStream_ReceiveTail = USBStream_ReceiveHead;
    USBStream_FlushCount++;
    USBStream_Open = true;
    USBStream_HelloDue = true;
    USBStream_ExitCritical(Primask);

    USBStream_ReleaseHeldPacket();
    USBStream_Process();
    return true;
}

void Stream_Close(void)
{
    if(!USBStream_Open)
    {
        return;
    }

    if(USBStream_HostListening)
    {
        (void)USBStream_Queue(USB_STREAM_TYPE_GOODBYE, NULL, 0U);
    }

    USBStream_Open = false;
    USBStream_HelloDue = false;

    /* Whatever the host sent for the game is no longer wanted. */
    {
        const uint32_t Primask = USBStream_EnterCritical();

        USBStream_ReceiveTail = USBStream_ReceiveHead;
        USBStream_FlushCount++;
        USBStream_ExitCritical(Primask);
    }

    USBStream_ReleaseHeldPacket();
}

bool Stream_IsHostListening(void)
{
    return USBStream_Configured && USBStream_HostListening;
}

bool Stream_Send(uint8_t Type, const void *Data, uint32_t Size)
{
    if(!USBStream_Open || !Stream_IsHostListening() || (Type < STREAM_FIRST_APP_TYPE))
    {
        return false;
    }

    /* The host hears HELLO before the game's first message. */
    if(USBStream_HelloDue)
    {
        USBStream_SendHello();

        if(USBStream_HelloDue)
        {
            return false;
        }
    }

    return USBStream_Queue(Type, Data, Size);
}

bool Stream_Receive(uint8_t *Type, void *Data, uint32_t Capacity, uint32_t *Size)
{
    if(!USBStream_Open)
    {
        return false;
    }

    USBStream_ReleaseHeldPacket();

    for(;;)
    {
        const uint32_t FlushCount = USBStream_FlushCount;
        const uint32_t Tail = USBStream_ReceiveTail;
        const uint32_t Waiting = USBStream_ReceiveHead - Tail;
        uint8_t Header[USB_STREAM_HEADER_SIZE];
        uint32_t Length;
        uint32_t Primask;
        bool Taken;

        if(Waiting < USB_STREAM_HEADER_SIZE)
        {
            return false;
        }

        USBStream_CopyOut(USBStream_ReceiveRing, Tail, Header, sizeof(Header));
        Length = (uint32_t)Header[0] | ((uint32_t)Header[1] << 8U);

        if((Length > STREAM_MESSAGE_MAX_SIZE) || (Header[3] != 0U))
        {
            /* Not a message boundary: the host broke the protocol, so drop what it sent. */
            Primask = USBStream_EnterCritical();

            if(FlushCount == USBStream_FlushCount)
            {
                USBStream_ReceiveTail = USBStream_ReceiveHead;
            }

            USBStream_ExitCritical(Primask);
            USBStream_ReleaseHeldPacket();
            return false;
        }

        if(Waiting < (USB_STREAM_HEADER_SIZE + Length))
        {
            return false;
        }

        if(Header[2] >= STREAM_FIRST_APP_TYPE)
        {
            USBStream_CopyOut(USBStream_ReceiveRing, Tail + USB_STREAM_HEADER_SIZE, Data, (Length < Capacity) ? Length : Capacity);
        }

        /* Take the message only if no flush emptied the ring meanwhile. */
        Primask = USBStream_EnterCritical();
        Taken = FlushCount == USBStream_FlushCount;

        if(Taken)
        {
            USBStream_ReceiveTail = Tail + USB_STREAM_HEADER_SIZE + Length;
        }

        USBStream_ExitCritical(Primask);
        USBStream_ReleaseHeldPacket();

        if(!Taken)
        {
            continue;
        }

        /* Types below the games' are the firmware's; none come from the host yet. */
        if(Header[2] < STREAM_FIRST_APP_TYPE)
        {
            continue;
        }

        *Type = Header[2];
        *Size = Length;
        return true;
    }
}

uint32_t Stream_GetSendSpace(void)
{
    uint32_t Free;

    if(!USBStream_Open || !Stream_IsHostListening())
    {
        return 0U;
    }

    /* A HELLO still to go takes its room first. */
    Free = USB_STREAM_RING_SIZE - (USBStream_HelloDue ? (USB_STREAM_HEADER_SIZE + USB_STREAM_HELLO_SIZE) : 0U) - (USBStream_TransmitHead - USBStream_TransmitTail);

    if(Free <= USB_STREAM_HEADER_SIZE)
    {
        return 0U;
    }

    Free -= USB_STREAM_HEADER_SIZE;
    return (Free > STREAM_MESSAGE_MAX_SIZE) ? STREAM_MESSAGE_MAX_SIZE : Free;
}
