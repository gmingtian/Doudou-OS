#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
void uac1_init(void);
void usb_fill_pcm(uint8_t *data,size_t bytes);
bool usb_reserve(void);
void usb_release(void);
void usb_report_ready(void);
void usb_report_error(const char *reason);
