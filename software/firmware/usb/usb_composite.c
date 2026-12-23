/**
 * @file usb_composite.c
 * @brief The DualSlide USB device: the DUALSLIDE drive and the stream, together.
 */

#include "usb_composite.h"

#include "chip.h"
#include "usb_device.h"
#include "usb_msc.h"
#include "usb_stream.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* -------------------------------------------------------------------------- */
/* Descriptor definitions                                                     */
/* -------------------------------------------------------------------------- */

#define USB_COMPOSITE_DESCRIPTOR_DEVICE         (0x01U)
#define USB_COMPOSITE_DESCRIPTOR_CONFIGURATION  (0x02U)
#define USB_COMPOSITE_DESCRIPTOR_STRING         (0x03U)
#define USB_COMPOSITE_DESCRIPTOR_INTERFACE      (0x04U)
#define USB_COMPOSITE_DESCRIPTOR_ENDPOINT       (0x05U)
#define USB_COMPOSITE_DESCRIPTOR_BOS            (0x0FU)
#define USB_COMPOSITE_DESCRIPTOR_CAPABILITY     (0x10U)
#define USB_COMPOSITE_CAPABILITY_PLATFORM       (0x05U)

#define USB_COMPOSITE_STRING_LANGUAGE           (0U)
#define USB_COMPOSITE_STRING_MANUFACTURER       (1U)
#define USB_COMPOSITE_STRING_PRODUCT            (2U)
#define USB_COMPOSITE_STRING_SERIAL             (3U)
#define USB_COMPOSITE_STRING_STREAM             (4U)
#define USB_COMPOSITE_STRING_BUFFER_SIZE        (64U)

#define USB_COMPOSITE_CONFIGURATION_LENGTH      (9U + 23U + 23U)

/* Vendor request codes the host learns from the BOS descriptor. */
#define USB_COMPOSITE_WEBUSB_VENDOR_CODE        (0x01U)
#define USB_COMPOSITE_MS_OS_VENDOR_CODE         (0x02U)

/* WebUSB GET_URL: wIndex 2, wValue the URL's index. Chrome may offer to open it on plug-in. */
#define USB_COMPOSITE_WEBUSB_GET_URL            (0x02U)
#define USB_COMPOSITE_LANDING_PAGE_INDEX        (1U)
#define USB_COMPOSITE_DESCRIPTOR_WEBUSB_URL     (0x03U)
#define USB_COMPOSITE_WEBUSB_SCHEME_HTTPS       (0x01U)
#define USB_COMPOSITE_LANDING_PAGE              "dualslide.usolder.com/#connect"
#define USB_COMPOSITE_MS_OS_DESCRIPTOR_INDEX    (0x07U)

#define USB_COMPOSITE_BOS_LENGTH                (5U + 24U + 28U)
#define USB_COMPOSITE_MS_OS_LENGTH              (10U + 8U + 8U + 20U + 132U)

#define USB_COMPOSITE_REQUEST_DIRECTION_IN      (0x80U)
#define USB_COMPOSITE_REQUEST_TYPE_MASK         (0x60U)
#define USB_COMPOSITE_REQUEST_TYPE_VENDOR       (0x40U)
#define USB_COMPOSITE_REQUEST_RECIPIENT_MASK    (0x1FU)
#define USB_COMPOSITE_RECIPIENT_DEVICE          (0x00U)
#define USB_COMPOSITE_RECIPIENT_INTERFACE       (0x01U)
#define USB_COMPOSITE_RECIPIENT_ENDPOINT        (0x02U)

#define USB_COMPOSITE_LOW_BYTE(Value)           ((uint8_t)((Value) & 0xFFU))
#define USB_COMPOSITE_HIGH_BYTE(Value)          ((uint8_t)(((Value) >> 8U) & 0xFFU))

/* -------------------------------------------------------------------------- */
/* Descriptors                                                                */
/* -------------------------------------------------------------------------- */

static const uint8_t USBComposite_DeviceDescriptor[] =
{
    18U, USB_COMPOSITE_DESCRIPTOR_DEVICE,
    0x10U, 0x02U,                                   /* bcdUSB 2.10, so hosts ask for the BOS descriptor */
    0x00U, 0x00U, 0x00U,                            /* Class defined per interface */
    USB_DEVICE_EP0_MAX_PACKET_SIZE,
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_VENDOR_ID), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_VENDOR_ID),
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_PRODUCT_ID), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_PRODUCT_ID),
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_DEVICE_RELEASE), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_DEVICE_RELEASE),
    USB_COMPOSITE_STRING_MANUFACTURER,
    USB_COMPOSITE_STRING_PRODUCT,
    USB_COMPOSITE_STRING_SERIAL,
    1U                                              /* bNumConfigurations */
};

static const uint8_t USBComposite_ConfigurationDescriptor[] =
{
    /* Configuration */
    9U, USB_COMPOSITE_DESCRIPTOR_CONFIGURATION,
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_CONFIGURATION_LENGTH), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_CONFIGURATION_LENGTH),
    2U,                                             /* bNumInterfaces */
    USB_COMPOSITE_CONFIGURATION_VALUE,
    0U,                                             /* iConfiguration */
    0x80U,                                          /* Bus powered */
    50U,                                            /* 100 mA */

    /* Interface 0: mass storage */
    9U, USB_COMPOSITE_DESCRIPTOR_INTERFACE,
    USB_COMPOSITE_MSC_INTERFACE, 0U, 2U,
    0x08U, 0x06U, 0x50U,                            /* Mass storage, SCSI transparent, bulk-only */
    0U,

    7U, USB_COMPOSITE_DESCRIPTOR_ENDPOINT,
    USB_COMPOSITE_MSC_ENDPOINT_IN, 0x02U,
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_MAX_PACKET_SIZE), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_MAX_PACKET_SIZE),
    0U,

    7U, USB_COMPOSITE_DESCRIPTOR_ENDPOINT,
    USB_COMPOSITE_MSC_ENDPOINT_OUT, 0x02U,
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_MAX_PACKET_SIZE), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_MAX_PACKET_SIZE),
    0U,

    /* Interface 1: the stream */
    9U, USB_COMPOSITE_DESCRIPTOR_INTERFACE,
    USB_COMPOSITE_STREAM_INTERFACE, 0U, 2U,
    USB_COMPOSITE_STREAM_CLASS, USB_COMPOSITE_STREAM_SUBCLASS, USB_COMPOSITE_STREAM_PROTOCOL,
    USB_COMPOSITE_STRING_STREAM,

    7U, USB_COMPOSITE_DESCRIPTOR_ENDPOINT,
    USB_COMPOSITE_STREAM_ENDPOINT_IN, 0x02U,
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_MAX_PACKET_SIZE), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_MAX_PACKET_SIZE),
    0U,

    7U, USB_COMPOSITE_DESCRIPTOR_ENDPOINT,
    USB_COMPOSITE_STREAM_ENDPOINT_OUT, 0x02U,
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_MAX_PACKET_SIZE), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_MAX_PACKET_SIZE),
    0U
};

_Static_assert(sizeof(USBComposite_ConfigurationDescriptor) == USB_COMPOSITE_CONFIGURATION_LENGTH,
               "Configuration descriptor length does not match wTotalLength");

static const uint8_t USBComposite_LanguageDescriptor[] =
{
    4U, USB_COMPOSITE_DESCRIPTOR_STRING, 0x09U, 0x04U   /* English (United States) */
};

/* The landing page as a WebUSB URL descriptor: the scheme byte stands for https://. */
static const struct __attribute__((packed))
{
    uint8_t Length;
    uint8_t DescriptorType;
    uint8_t Scheme;
    char Url[sizeof(USB_COMPOSITE_LANDING_PAGE) - 1U] __attribute__((nonstring));  /* No terminating zero */
} USBComposite_LandingPage =
{
    (uint8_t)(3U + sizeof(USB_COMPOSITE_LANDING_PAGE) - 1U),
    USB_COMPOSITE_DESCRIPTOR_WEBUSB_URL,
    USB_COMPOSITE_WEBUSB_SCHEME_HTTPS,
    USB_COMPOSITE_LANDING_PAGE
};

/*
 * BOS: the WebUSB capability (with the website as its landing page) and the Microsoft OS 2.0
 * capability, which points Windows at USBComposite_MsOsDescriptorSet.
 */
static const uint8_t USBComposite_BosDescriptor[] =
{
    5U, USB_COMPOSITE_DESCRIPTOR_BOS,
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_BOS_LENGTH), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_BOS_LENGTH),
    2U,                                             /* bNumDeviceCaps */

    /* WebUSB platform capability, {3408B638-09A9-47A0-8BFD-A0768815B665} */
    24U, USB_COMPOSITE_DESCRIPTOR_CAPABILITY, USB_COMPOSITE_CAPABILITY_PLATFORM, 0x00U,
    0x38U, 0xB6U, 0x08U, 0x34U, 0xA9U, 0x09U, 0xA0U, 0x47U,
    0x8BU, 0xFDU, 0xA0U, 0x76U, 0x88U, 0x15U, 0xB6U, 0x65U,
    0x00U, 0x01U,                                   /* bcdVersion 1.00 */
    USB_COMPOSITE_WEBUSB_VENDOR_CODE,
    USB_COMPOSITE_LANDING_PAGE_INDEX,               /* iLandingPage */

    /* Microsoft OS 2.0 platform capability, {D8DD60DF-4589-4CC7-9CD2-659D9E648A9F} */
    28U, USB_COMPOSITE_DESCRIPTOR_CAPABILITY, USB_COMPOSITE_CAPABILITY_PLATFORM, 0x00U,
    0xDFU, 0x60U, 0xDDU, 0xD8U, 0x89U, 0x45U, 0xC7U, 0x4CU,
    0x9CU, 0xD2U, 0x65U, 0x9DU, 0x9EU, 0x64U, 0x8AU, 0x9FU,
    0x00U, 0x00U, 0x03U, 0x06U,                     /* dwWindowsVersion: Windows 8.1 */
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_MS_OS_LENGTH), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_MS_OS_LENGTH),
    USB_COMPOSITE_MS_OS_VENDOR_CODE,
    0x00U                                           /* bAltEnumCode */
};

_Static_assert(sizeof(USBComposite_BosDescriptor) == USB_COMPOSITE_BOS_LENGTH, "BOS descriptor length does not match wTotalLength");

/*
 * Microsoft OS 2.0 descriptor set: WinUSB for the stream interface alone, with
 * its own device interface GUID, {E34272EA-E1C6-4C2D-9548-5626E0A80F88}.
 */
static const uint8_t USBComposite_MsOsDescriptorSet[] =
{
    /* Set header */
    10U, 0x00U, 0x00U, 0x00U,
    0x00U, 0x00U, 0x03U, 0x06U,                     /* Windows 8.1 */
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_MS_OS_LENGTH), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_MS_OS_LENGTH),

    /* Configuration subset header: the first configuration (an index, not its value) */
    8U, 0x00U, 0x01U, 0x00U,
    0x00U, 0x00U,
    USB_COMPOSITE_LOW_BYTE(USB_COMPOSITE_MS_OS_LENGTH - 10U), USB_COMPOSITE_HIGH_BYTE(USB_COMPOSITE_MS_OS_LENGTH - 10U),

    /* Function subset header: the stream interface */
    8U, 0x00U, 0x02U, 0x00U,
    USB_COMPOSITE_STREAM_INTERFACE, 0x00U,
    USB_COMPOSITE_LOW_BYTE(8U + 20U + 132U), USB_COMPOSITE_HIGH_BYTE(8U + 20U + 132U),

    /* Compatible ID: WINUSB */
    20U, 0x00U, 0x03U, 0x00U,
    'W', 'I', 'N', 'U', 'S', 'B', 0x00U, 0x00U,
    0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,

    /* Registry property: DeviceInterfaceGUIDs, REG_MULTI_SZ */
    132U, 0x00U, 0x04U, 0x00U,
    0x07U, 0x00U,                                   /* REG_MULTI_SZ */
    42U, 0x00U,                                     /* Name length */
    'D', 0, 'e', 0, 'v', 0, 'i', 0, 'c', 0, 'e', 0, 'I', 0, 'n', 0, 't', 0, 'e', 0, 'r', 0,
    'f', 0, 'a', 0, 'c', 0, 'e', 0, 'G', 0, 'U', 0, 'I', 0, 'D', 0, 's', 0, 0, 0,
    80U, 0x00U,                                     /* Data length */
    '{', 0, 'E', 0, '3', 0, '4', 0, '2', 0, '7', 0, '2', 0, 'E', 0, 'A', 0, '-', 0,
    'E', 0, '1', 0, 'C', 0, '6', 0, '-', 0, '4', 0, 'C', 0, '2', 0, 'D', 0, '-', 0,
    '9', 0, '5', 0, '4', 0, '8', 0, '-', 0, '5', 0, '6', 0, '2', 0, '6', 0, 'E', 0,
    '0', 0, 'A', 0, '8', 0, '0', 0, 'F', 0, '8', 0, '8', 0, '}', 0, 0, 0, 0, 0
};

_Static_assert(sizeof(USBComposite_MsOsDescriptorSet) == USB_COMPOSITE_MS_OS_LENGTH, "MS OS 2.0 descriptor set length does not match");

/* -------------------------------------------------------------------------- */
/* Private function declarations                                              */
/* -------------------------------------------------------------------------- */

static bool USBComposite_GetDescriptor(void *Context, uint8_t DescriptorType, uint8_t DescriptorIndex,
                                       uint16_t LanguageId, const uint8_t **Data, uint16_t *Length);
static bool USBComposite_SetConfiguration(void *Context, uint8_t ConfigurationValue);
static bool USBComposite_SetInterface(void *Context, uint8_t InterfaceNumber, uint8_t AlternateSetting);
static bool USBComposite_GetInterface(void *Context, uint8_t InterfaceNumber, uint8_t *AlternateSetting);
static bool USBComposite_HandleRequest(void *Context, const USBDevice_SetupPacketTypeDef *Setup, USBDevice_ControlDataTypeDef *Data);
static bool USBComposite_HandleControlOut(void *Context, const USBDevice_SetupPacketTypeDef *Setup, const uint8_t *Data, uint16_t Length);
static void USBComposite_HandleOutComplete(void *Context, uint8_t EndpointAddress, uint8_t *Data, uint16_t Length);
static void USBComposite_HandleInComplete(void *Context, uint8_t EndpointAddress);

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static const USBDevice_ConfigTypeDef USBComposite_Function =
{
    .GetDescriptor = USBComposite_GetDescriptor,
    .SetConfiguration = USBComposite_SetConfiguration,
    .SetInterface = USBComposite_SetInterface,
    .GetInterface = USBComposite_GetInterface,
    .HandleRequest = USBComposite_HandleRequest,
    .ControlOutComplete = USBComposite_HandleControlOut,
    .OutTransferComplete = USBComposite_HandleOutComplete,
    .InTransferComplete = USBComposite_HandleInComplete,
    .Context = NULL
};

static uint8_t USBComposite_StringBuffer[USB_COMPOSITE_STRING_BUFFER_SIZE];

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

/*
 * The chip's unique ID in 24 hexadecimal digits, so computers tell one
 * DualSlide from another. Bulk-Only Transport asks for at least 12.
 */
static const char *USBComposite_SerialNumber(void)
{
    static const char Digits[] = "0123456789ABCDEF";
    static char Text[(CHIP_UNIQUE_ID_WORDS * 8U) + 1U];
    uint32_t Id[CHIP_UNIQUE_ID_WORDS];
    uint32_t Position = 0U;

    Chip_GetUniqueId(Id);

    for(uint32_t Word = 0U; Word < CHIP_UNIQUE_ID_WORDS; Word++)
    {
        for(int32_t Shift = 28; Shift >= 0; Shift -= 4)
        {
            Text[Position++] = Digits[(Id[Word] >> (uint32_t)Shift) & 0xFU];
        }
    }

    Text[Position] = '\0';
    return Text;
}

static uint16_t USBComposite_BuildString(const char *Text)
{
    uint16_t Length = 2U;

    while((*Text != '\0') && ((Length + 2U) <= sizeof(USBComposite_StringBuffer)))
    {
        USBComposite_StringBuffer[Length] = (uint8_t)*Text;
        USBComposite_StringBuffer[Length + 1U] = 0U;
        Length = (uint16_t)(Length + 2U);
        Text++;
    }

    USBComposite_StringBuffer[0] = (uint8_t)Length;
    USBComposite_StringBuffer[1] = USB_COMPOSITE_DESCRIPTOR_STRING;

    return Length;
}

/* The function an interface belongs to, or NULL. */
static const USBDevice_ConfigTypeDef *USBComposite_FunctionForInterface(uint8_t InterfaceNumber)
{
    switch(InterfaceNumber)
    {
        case USB_COMPOSITE_MSC_INTERFACE:
            return USBMSC_GetFunction();

        case USB_COMPOSITE_STREAM_INTERFACE:
            return USBStream_GetFunction();

        default:
            return NULL;
    }
}

/* The function an endpoint belongs to, or NULL. */
static const USBDevice_ConfigTypeDef *USBComposite_FunctionForEndpoint(uint8_t EndpointAddress)
{
    switch(EndpointAddress & 0x0FU)
    {
        case (USB_COMPOSITE_MSC_ENDPOINT_OUT & 0x0FU):
            return USBMSC_GetFunction();

        case (USB_COMPOSITE_STREAM_ENDPOINT_OUT & 0x0FU):
            return USBStream_GetFunction();

        default:
            return NULL;
    }
}

/* The function a class or vendor request is for, or NULL. */
static const USBDevice_ConfigTypeDef *USBComposite_FunctionForRequest(const USBDevice_SetupPacketTypeDef *Setup)
{
    switch(Setup->RequestType & USB_COMPOSITE_REQUEST_RECIPIENT_MASK)
    {
        case USB_COMPOSITE_RECIPIENT_INTERFACE:
            return USBComposite_FunctionForInterface((uint8_t)Setup->Index);

        case USB_COMPOSITE_RECIPIENT_ENDPOINT:
            return USBComposite_FunctionForEndpoint((uint8_t)Setup->Index);

        default:
            return NULL;
    }
}

/* -------------------------------------------------------------------------- */
/* USB function callbacks                                                     */
/* -------------------------------------------------------------------------- */

static bool USBComposite_GetDescriptor(void *Context, uint8_t DescriptorType, uint8_t DescriptorIndex,
                                       uint16_t LanguageId, const uint8_t **Data, uint16_t *Length)
{
    (void)Context;
    (void)LanguageId;

    switch(DescriptorType)
    {
        case USB_COMPOSITE_DESCRIPTOR_DEVICE:
            *Data = USBComposite_DeviceDescriptor;
            *Length = sizeof(USBComposite_DeviceDescriptor);
            return true;

        case USB_COMPOSITE_DESCRIPTOR_CONFIGURATION:
            *Data = USBComposite_ConfigurationDescriptor;
            *Length = sizeof(USBComposite_ConfigurationDescriptor);
            return true;

        case USB_COMPOSITE_DESCRIPTOR_BOS:
            *Data = USBComposite_BosDescriptor;
            *Length = sizeof(USBComposite_BosDescriptor);
            return true;

        case USB_COMPOSITE_DESCRIPTOR_STRING:
            switch(DescriptorIndex)
            {
                case USB_COMPOSITE_STRING_LANGUAGE:
                    *Data = USBComposite_LanguageDescriptor;
                    *Length = sizeof(USBComposite_LanguageDescriptor);
                    return true;

                case USB_COMPOSITE_STRING_MANUFACTURER:
                    *Length = USBComposite_BuildString("DualSlide");
                    break;

                case USB_COMPOSITE_STRING_PRODUCT:
                    *Length = USBComposite_BuildString("DualSlide");
                    break;

                case USB_COMPOSITE_STRING_SERIAL:
                    *Length = USBComposite_BuildString(USBComposite_SerialNumber());
                    break;

                case USB_COMPOSITE_STRING_STREAM:
                    *Length = USBComposite_BuildString("DualSlide Stream");
                    break;

                default:
                    return false;
            }

            *Data = USBComposite_StringBuffer;
            return true;

        default:
            return false;
    }
}

static bool USBComposite_SetConfiguration(void *Context, uint8_t ConfigurationValue)
{
    const USBDevice_ConfigTypeDef *Storage = USBMSC_GetFunction();
    const USBDevice_ConfigTypeDef *Stream = USBStream_GetFunction();

    (void)Context;

    if((ConfigurationValue != 0U) && (ConfigurationValue != USB_COMPOSITE_CONFIGURATION_VALUE))
    {
        return false;
    }

    if(!Storage->SetConfiguration(Storage->Context, ConfigurationValue))
    {
        return false;
    }

    if(!Stream->SetConfiguration(Stream->Context, ConfigurationValue))
    {
        (void)Storage->SetConfiguration(Storage->Context, 0U);
        return false;
    }

    return true;
}

static bool USBComposite_SetInterface(void *Context, uint8_t InterfaceNumber, uint8_t AlternateSetting)
{
    const USBDevice_ConfigTypeDef *Function = USBComposite_FunctionForInterface(InterfaceNumber);

    (void)Context;

    return (Function != NULL) && (Function->SetInterface != NULL) &&
           Function->SetInterface(Function->Context, InterfaceNumber, AlternateSetting);
}

static bool USBComposite_GetInterface(void *Context, uint8_t InterfaceNumber, uint8_t *AlternateSetting)
{
    const USBDevice_ConfigTypeDef *Function = USBComposite_FunctionForInterface(InterfaceNumber);

    (void)Context;

    return (Function != NULL) && (Function->GetInterface != NULL) &&
           Function->GetInterface(Function->Context, InterfaceNumber, AlternateSetting);
}

static bool USBComposite_HandleRequest(void *Context, const USBDevice_SetupPacketTypeDef *Setup, USBDevice_ControlDataTypeDef *Data)
{
    const USBDevice_ConfigTypeDef *Function;

    (void)Context;

    /* Windows asks for its Microsoft OS 2.0 descriptor set, and Chrome for the WebUSB landing page. */
    if(((Setup->RequestType & USB_COMPOSITE_REQUEST_RECIPIENT_MASK) == USB_COMPOSITE_RECIPIENT_DEVICE) &&
       ((Setup->RequestType & USB_COMPOSITE_REQUEST_TYPE_MASK) == USB_COMPOSITE_REQUEST_TYPE_VENDOR))
    {
        if((Setup->RequestType & USB_COMPOSITE_REQUEST_DIRECTION_IN) == 0U)
        {
            return false;
        }

        if((Setup->Request == USB_COMPOSITE_MS_OS_VENDOR_CODE) && (Setup->Index == USB_COMPOSITE_MS_OS_DESCRIPTOR_INDEX))
        {
            Data->InData = USBComposite_MsOsDescriptorSet;
            Data->InLength = sizeof(USBComposite_MsOsDescriptorSet);
            return true;
        }

        if((Setup->Request == USB_COMPOSITE_WEBUSB_VENDOR_CODE) && (Setup->Index == USB_COMPOSITE_WEBUSB_GET_URL) &&
           (Setup->Value == USB_COMPOSITE_LANDING_PAGE_INDEX))
        {
            Data->InData = (const uint8_t *)&USBComposite_LandingPage;
            Data->InLength = sizeof(USBComposite_LandingPage);
            return true;
        }

        return false;
    }

    Function = USBComposite_FunctionForRequest(Setup);

    return (Function != NULL) && (Function->HandleRequest != NULL) && Function->HandleRequest(Function->Context, Setup, Data);
}

static bool USBComposite_HandleControlOut(void *Context, const USBDevice_SetupPacketTypeDef *Setup, const uint8_t *Data, uint16_t Length)
{
    const USBDevice_ConfigTypeDef *Function = USBComposite_FunctionForRequest(Setup);

    (void)Context;

    return (Function != NULL) && (Function->ControlOutComplete != NULL) &&
           Function->ControlOutComplete(Function->Context, Setup, Data, Length);
}

static void USBComposite_HandleOutComplete(void *Context, uint8_t EndpointAddress, uint8_t *Data, uint16_t Length)
{
    const USBDevice_ConfigTypeDef *Function = USBComposite_FunctionForEndpoint(EndpointAddress);

    (void)Context;

    if((Function != NULL) && (Function->OutTransferComplete != NULL))
    {
        Function->OutTransferComplete(Function->Context, EndpointAddress, Data, Length);
    }
}

static void USBComposite_HandleInComplete(void *Context, uint8_t EndpointAddress)
{
    const USBDevice_ConfigTypeDef *Function = USBComposite_FunctionForEndpoint(EndpointAddress);

    (void)Context;

    if((Function != NULL) && (Function->InTransferComplete != NULL))
    {
        Function->InTransferComplete(Function->Context, EndpointAddress);
    }
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

bool USBComposite_Init(const USBMSC_MediaTypeDef *Media)
{
    if(!USBMSC_Init(Media))
    {
        return false;
    }

    USBStream_Init();

    return USBDevice_Init(&USBComposite_Function);
}

void USBComposite_Deinit(void)
{
    USBDevice_Deinit();
    USBMSC_Deinit();
}
