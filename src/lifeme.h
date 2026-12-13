#pragma once
#include "usb/usb_host.h"

enum { REMOTE_LOUDER=1, REMOTE_QUIETER=2, REMOTE_PLAY=4 };
bool lifeme_open(usb_host_client_handle_t client,usb_device_handle_t device,const usb_config_desc_t *config);
void lifeme_close(usb_host_client_handle_t client,usb_device_handle_t device);
