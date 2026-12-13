#pragma once
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "interface.h"
#include "track.h"
void dac_init(void);
void dac_set_buffer(StreamBufferHandle_t audio);
const char *dac_status(void);
bool dac_ready(void);
bool dac_take_loss(void);
void dac_gate(bool enable);
void dac_set_volume(unsigned percent);
char dac_remote_key(void);
bool dac_remote_online(void);
void dac_discard(void);
