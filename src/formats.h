#pragma once
#include <stdint.h>
#include <stdbool.h>
bool codec_supports(const char *extension);
bool codec_open(const char *path, unsigned *rate, unsigned *channels);
int codec_read(int16_t *samples, unsigned frames);
int codec_progress(void);
void codec_close(void);
int codec_kbps(void);

extern uint8_t codec_input[2048];
