#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    char song[504];
    union { char visible_names[4][97]; char confirm_name[256]; };
    unsigned catalog_generation;
    size_t count, current, selected;
    unsigned ms, total_ms, volume, page, menu, brightness, key_volume, timeout;
    int seek_direction;
    int progress, kbps;
    unsigned meter[2],play_mode;
    bool mode_feedback,name_selected,action_selected,renaming_list;
    bool paused, usb, remote, radio_source,auto_sync,recent_radio;
    const char *notice;
    char query[24];
    size_t results, visible[4], visible_count;
    bool volume_overlay, brightness_overlay, wifi_enabled;
    char clock[24], ip[16], wifi_name[33];
    const char *net_status;
    bool memory_info;
    uint8_t pcm_kib,pcm_capacity_kib;
    unsigned swap_in,swap_out,swap_kib,swap_resident_kib;
    unsigned sd_clock_khz;
    bool online, scanning, joining, synced, sending;
    char rows[4][97], location[120], filename[120];
    bool radio_saved[4],radio_saved_only,radio_searching;
    unsigned radio_page;
    bool folders[4], locked[4];
    unsigned accent,heap_free,heap_largest,heap_low;
    unsigned row_count, row_selected, row_total, password_len;
    uint64_t file_size,sd_total,sd_free;
    bool previewing,recording,level_valid,level_relative,card_reading,clock_awake;
    int tilt_x,tilt_y;
    unsigned level_samples;
    const char *hint, *timer_alert, *os_version;
} PlayerView;
enum { NOW_PLAYING, LIBRARY, LYRICS, HOME_SCREEN, SETTINGS, DEVICE_INFO,
       FILE_HOME, FILE_LIST, FILE_INFO, TRANSFER_MENU, LAN_TRANSFER, WIFI_SETTINGS, WIFI_LIST, WIFI_PASSWORD, BOOK_SHELF, BOOK_READER, UPDATE_FILES, UPDATE_SCREEN, TIME_SETTINGS, TIME_EDIT, RECORDER, IR_REMOTE, LEVEL, IR_FILES, DIGITAL_CLOCK, RECORDING_LIST, TOOLBOX, CALCULATOR, POMODORO, TIMERS, FILE_DELETE, NOTES, NOTE_EDIT, PLAYLISTS, PLAYLIST_TRACKS, PLAYLIST_NAME, NOTE_RENAME, MUSIC_MENU, PLAYLIST_PICK, PLAYLIST_CONFIRM, RADIO_STATIONS, RADIO_PLAYER, RECENT };
enum {HOME_TOOLBOX=5, HOME_CLOCK=6, HOME_NOTES=7, HOME_APPS=8, HOME_PAGES=(HOME_APPS+1)/2};
void board_set_accent(unsigned index);
void board_init(void);
void board_boot_animation(void);
void board_disk_screen(const char *status,const char *hint);
void board_click(unsigned level);
void ui_start(void);
void ui_sleep(bool asleep);
unsigned ui_draws(void);
// Local duration scans and radio prefetch are mutually exclusive.
bool media_worker_submit(void (*run)(void *),void *arg);
void board_brightness(unsigned value);
void ui_update(const PlayerView *state);
enum { KEY_DIM=0x13, KEY_BRIGHTEN=0x14, KEY_NOTE_LEFT=0x1c, KEY_NOTE_RIGHT=0x1d, KEY_VOLUME_DOWN_10=0x11, KEY_VOLUME_UP_10=0x12 };
char read_key(bool volume_gestures,bool home_navigation);
bool speaker_writable(void);
enum { SPEAKER_BLOCK_FRAMES=1024 };
// Consumes the output block, which may be downmixed in place.
bool speaker_play(int16_t *stereo, size_t frames, unsigned volume);
void speaker_stop(void);
#ifdef __cplusplus
}
#endif
