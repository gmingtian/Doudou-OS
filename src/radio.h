#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum { RADIO_NAME=96, RADIO_URL=384 };
typedef struct {char name[RADIO_NAME],url[RADIO_URL];} RadioStation;
typedef struct {
    unsigned cursor,count,top;
    bool indexed,only_saved,saved_pass;
    char query[24];
    uint64_t *saved;
    unsigned saved_count;
    uint64_t row_keys[4],playing_key;
    unsigned playing_index;
    FILE *scan;
    char rows[4][RADIO_NAME];
    RadioStation selected;
} RadioCatalog;
uint64_t radio_key(const char *url);
bool radio_saved(const RadioCatalog *catalog,uint64_t key);
void radio_catalog_load(RadioCatalog *catalog,unsigned cursor);
void radio_catalog_move(RadioCatalog *catalog,unsigned cursor);
void radio_catalog_begin(RadioCatalog *catalog,unsigned cursor);
void radio_catalog_step(RadioCatalog *catalog);
void radio_catalog_close(RadioCatalog *catalog);

// Icecast metadata is interleaved with audio and can span arbitrary network reads.
typedef struct {
    unsigned interval,audio_left,metadata_left,used;
    char metadata[256];
} IcyReader;
typedef bool (*RadioBytes)(void *context,const uint8_t *data,size_t size);
typedef void (*RadioTitle)(void *context,const char *title);
bool icy_feed(IcyReader *r,const uint8_t *data,size_t n,RadioBytes audio,RadioTitle title,void *context);

typedef struct LiveAudio LiveAudio;
typedef size_t (*RadioPull)(void *context,uint8_t *out,size_t size);
LiveAudio *live_audio_create(bool aac);
void live_audio_reset(LiveAudio *d);
int live_audio_read(LiveAudio *d,RadioPull pull,void *context,int16_t *out,size_t frames);
int live_audio_kbps(const LiveAudio *d);
void live_audio_free(LiveAudio *d);

// The player task owns the session. The HTTP worker only produces compressed bytes.
bool radio_http_prepare(const char *url);
void radio_http_release(void);
bool radio_http_start(const char *url,bool direct);
bool radio_http_retryable(void);
void radio_http_cancel(void);
bool radio_http_reap(void);
const char *radio_http_status(void);
void radio_http_title(char *out,size_t capacity);
int radio_http_read(int16_t *out,size_t frames);
int radio_http_kbps(void);
