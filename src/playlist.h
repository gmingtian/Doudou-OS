#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define PLAYLIST_ROOT "/sd/Playlists"
#define PLAYLIST_PATH 288

typedef struct {
    char path[PLAYLIST_PATH];
    size_t count;
    unsigned region;
} SongList;

bool list_valid_path(const char *path);
const char *list_create(const char *name, char *out, size_t cap);
const char *list_rename(char *path,const char *name,char *out,size_t cap);
bool list_recover(void);
const char *list_add_selected(const char *path,const uint8_t *selection,size_t count,size_t *added);
const char *list_remove(const SongList *list,size_t pos);
const char *list_append(const char *path, size_t song);
const char *list_begin(SongList *list, const char *path, unsigned region);
const char *list_scan_step(SongList *list);
bool list_scanning(void);
void list_cancel(void);
bool list_track(const SongList *list, size_t pos, size_t *song);

// A reversible mapping of queue positions, with constant memory for any library size.
typedef struct {uint32_t seed,rank,shift;} Shuffle;
void shuffle_start(Shuffle *s,uint32_t count,uint32_t current,uint32_t seed);
uint32_t shuffle_step(Shuffle *s,uint32_t count,int direction);
