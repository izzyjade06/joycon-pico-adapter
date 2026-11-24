// USB identity: Nintendo's Joy-Con Charging Grip (057E:200E) with two HID interfaces,
// interface 0 = right Joy-Con, interface 1 = left (SDL's CalculateControllerType),
// plus (ADAPTER_CDC) a serial port for logs and commands as interfaces 2-3.
#include <string.h>

#include "tusb.h"

#define USB_VID 0x057E
#define USB_PID 0x200E

static tusb_desc_device_t const desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
#if ADAPTER_CDC
    .bDeviceClass = TUSB_CLASS_MISC,  // composite with an interface association (CDC)
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
#else
    .bDeviceClass = 0x00,
    .bDeviceSubClass = 0x00,
    .bDeviceProtocol = 0x00,
#endif
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USB_VID,
    .idProduct = USB_PID,
    .bcdDevice = 0x0210,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

uint8_t const* tud_descriptor_device_cb(void) {
    return (uint8_t const*)&desc_device;
}

// One report map per Joy-Con: 63-byte input reports 0x30 (full state), 0x21 (subcommand reply),
// 0x81 (USB command ack); 63-byte output reports 0x01, 0x10, 0x80, 0x82.
#define IN_REPORT(id) 0x85, id, 0x09, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 63, 0x81, 0x02
#define OUT_REPORT(id) 0x85, id, 0x09, 0x02, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 63, 0x91, 0x02
static uint8_t const desc_hid_report[] = {
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x04,        // Usage (Joystick), as Nintendo's own pads report
    0xA1, 0x01,        // Collection (Application)
    0x06, 0x00, 0xFF,  //   Usage Page (Vendor)
    IN_REPORT(0x30), IN_REPORT(0x21), IN_REPORT(0x81),
    OUT_REPORT(0x01), OUT_REPORT(0x10), OUT_REPORT(0x80), OUT_REPORT(0x82),
    0xC0,
};

uint8_t const* tud_hid_descriptor_report_cb(uint8_t instance) {
    (void)instance;
    return desc_hid_report;
}

enum { ITF_RIGHT = 0, ITF_LEFT = 1,
#if ADAPTER_CDC
       ITF_CDC, ITF_CDC_DATA,
#endif
       ITF_TOTAL };

#if ADAPTER_CDC
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + 2 * TUD_HID_INOUT_DESC_LEN + TUD_CDC_DESC_LEN)
#else
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + 2 * TUD_HID_INOUT_DESC_LEN)
#endif

static uint8_t const desc_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_TOTAL, 0, CONFIG_TOTAL_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 500),
    TUD_HID_INOUT_DESCRIPTOR(ITF_RIGHT, 4, HID_ITF_PROTOCOL_NONE, sizeof(desc_hid_report), 0x01, 0x81, 64, 8),
    TUD_HID_INOUT_DESCRIPTOR(ITF_LEFT, 5, HID_ITF_PROTOCOL_NONE, sizeof(desc_hid_report), 0x02, 0x82, 64, 8),
#if ADAPTER_CDC
    TUD_CDC_DESCRIPTOR(ITF_CDC, 6, 0x83, 8, 0x04, 0x84, 64),
#endif
};

uint8_t const* tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return desc_configuration;
}

static char const* string_desc_arr[] = {
    (const char[]){0x09, 0x04},  // English
    "Nintendo Co., Ltd.",
    "Joy-Con Charging Grip",
    "000000000001",
    "Joy-Con (R)",
    "Joy-Con (L)",
    "Joy-Con adapter log",
};

static uint16_t _desc_str[32 + 1];

uint16_t const* tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    size_t chr_count;
    if (index == 0) {
        _desc_str[1] = 0x0409;
        chr_count = 1;
    } else {
        if (index >= sizeof(string_desc_arr) / sizeof(string_desc_arr[0]))
            return NULL;
        const char* str = string_desc_arr[index];
        chr_count = strlen(str);
        if (chr_count > 31)
            chr_count = 31;
        for (size_t i = 0; i < chr_count; i++)
            _desc_str[1 + i] = str[i];
    }
    _desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));
    return _desc_str;
}
