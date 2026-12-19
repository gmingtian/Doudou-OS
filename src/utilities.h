#pragma once
#include "interface.h"
#ifdef __cplusplus
extern "C" {
#endif
void speaker_release(void);
bool speaker_idle(void);
void speaker_pause(bool paused);
size_t speaker_buffered_frames(void);
size_t speaker_buffer_bytes(void);
bool recorder_old_name(const char *s);
void recorder_migrate(void);
const char *recorder_start(void);
bool recorder_active(void);
const char *recorder_poll(void);
const char *recorder_finish(void);
const char *recorder_saved(void);
void recorder_check_saved(void);
void recorder_view(PlayerView *v);

void level_enter(void);
void level_sample(void);
bool level_zero(void);
void level_reset(void);
void level_view(PlayerView *v);

void remote_close(void);
const char *remote_load(const char *path);
void remote_select_profile(int step);
void remote_select_key(int step);
const char *remote_send(void);
void remote_view(PlayerView *v);
#ifdef __cplusplus
}
#endif
