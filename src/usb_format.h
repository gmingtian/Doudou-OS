#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct {
    uint8_t control, clock, iface, alt, endpoint, feedback, feedback_bytes;
    uint16_t max_packet;
    bool clock_writable;
} UsbFormat;
bool usb_stereo_format(const uint8_t *descs,size_t length,UsbFormat *result);
