#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
bool wav_data(FILE *file, uint32_t *size, unsigned *rate, unsigned *channels);
bool track_open(const char *path);
typedef enum {TRACK_OPEN_OK, TRACK_OPEN_MEMORY, TRACK_OPEN_FILE, TRACK_OPEN_FORMAT} TrackOpenError;
TrackOpenError track_open_error(void);
void track_close(void);
bool track_loaded(void);
// Returns output frames, zero at end, or -1 on a storage error.
int track_read(int16_t *stereo, size_t frames);
// Return false while extending the index. Poll between blocks to allow cancellation.
bool track_prepare_seek(uint64_t target);
bool track_seek(uint64_t target, uint64_t *position);

int track_progress(void);
int track_kbps(void);
unsigned track_duration(void);
