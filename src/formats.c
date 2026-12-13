#include "formats.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_audio_dec_default.h"
#include "esp_log.h"

static const struct { const char *ext; esp_audio_simple_dec_type_t type; } types[] = {
    {".flac",ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC},{".aac",ESP_AUDIO_SIMPLE_DEC_TYPE_AAC},
    {".m4a",ESP_AUDIO_SIMPLE_DEC_TYPE_M4A},{".ogg",ESP_AUDIO_SIMPLE_DEC_TYPE_OGG},
    {".opus",ESP_AUDIO_SIMPLE_DEC_TYPE_OGG},{".wav",ESP_AUDIO_SIMPLE_DEC_TYPE_WAV}
};
static FILE *file;
static long file_size;
static esp_audio_simple_dec_handle_t decoder;
static esp_audio_simple_dec_info_t info;
// The player closes local files before it starts the radio worker and
// reaps the worker before reopening a file. Share the same input workspace.
uint8_t codec_input[2048];
static uint8_t *decoded;
static unsigned start, end, cursor, limit, capacity;
static bool registered;
static long audio_start;
static uint64_t decoded_frames;

bool codec_supports(const char *ext)
{
    for (unsigned i=0;i<sizeof types/sizeof *types;i++)
        if (!strcasecmp(ext,types[i].ext)) return true;
    return false;
}

void codec_close(void)
{
    if (decoder) esp_audio_simple_dec_close(decoder);
    if (file) fclose(file);
    free(decoded);
    file=NULL; decoder=NULL; decoded=NULL;
    start=end=cursor=limit=capacity=0;
}

static int refill(void)
{
    for (;;) {
        if (start==end) {
            end=fread(codec_input,1,sizeof codec_input,file);
            start=0;
            if (!end) return ferror(file) ? -1 : 0;
        }
        esp_audio_simple_dec_raw_t in={.buffer=codec_input+start,.len=end-start,.eos=ftell(file)>=file_size};
        esp_audio_simple_dec_out_t out={.buffer=decoded,.len=capacity};
        esp_audio_err_t err=esp_audio_simple_dec_process(decoder,&in,&out);
        if (err==ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
            if (out.needed_size<=capacity || out.needed_size>96*1024) return -1;
            uint8_t *p=realloc(decoded,out.needed_size);
            if (!p) { ESP_LOGE("codec","PCM buffer allocation failed: %u",(unsigned)out.needed_size);return -1; }
            capacity=out.needed_size; decoded=p;
            continue;
        }
        if (err!=ESP_AUDIO_ERR_OK || in.consumed>in.len || (!in.consumed && !out.decoded_size)) {
            ESP_LOGE("codec","decode result=%d input=%u consumed=%u output=%u",err,(unsigned)in.len,
                     (unsigned)in.consumed,(unsigned)out.decoded_size);
            return -1;
        }
        start+=in.consumed;
        if (out.decoded_size) {
            cursor=0; limit=out.decoded_size;
            return 1;
        }
    }
}

bool codec_open(const char *path, unsigned *rate, unsigned *channels)
{
    const char *ext=strrchr(path,'.');
    esp_audio_simple_dec_cfg_t config={0};
    if (!ext || !codec_supports(ext)) return false;
    for (unsigned i=0;i<sizeof types/sizeof *types;i++)
        if (!strcasecmp(ext,types[i].ext)) config.dec_type=types[i].type;
    if (!registered) {
        if (esp_audio_dec_register_default()!=ESP_AUDIO_ERR_OK ||
            esp_audio_simple_dec_register_default()!=ESP_AUDIO_ERR_OK) return false;
        registered=true;
    }
    file=fopen(path,"rb");
    if (!file) return false;
    fseek(file,0,SEEK_END); file_size=ftell(file); rewind(file);
    capacity=4096; decoded=malloc(capacity);
    if (decoded && esp_audio_simple_dec_open(&config,&decoder)==ESP_AUDIO_ERR_OK &&
        refill()>0 && esp_audio_simple_dec_get_info(decoder,&info)==ESP_AUDIO_ERR_OK &&
        (info.channel==1 || info.channel==2) && info.sample_rate>=8000 && info.sample_rate<=96000 &&
        (info.bits_per_sample==16 || info.bits_per_sample==24 || info.bits_per_sample==32)) {
        audio_start=ftell(file)-(end-start);decoded_frames=0;
        *rate=info.sample_rate; *channels=info.channel;
        return true;
    }
    codec_close();
    return false;
}

int codec_progress(void)
{
    return file && file_size>0 ? (int)((int64_t)ftell(file)*1000/file_size) : 0;
}

int codec_read(int16_t *samples,unsigned frames)
{
    if (cursor==limit) { int res=refill(); if (res<=0) return res; }
    unsigned width=info.bits_per_sample/8, frame_size=width*info.channel;
    if ((limit-cursor)%frame_size) return -1;
    unsigned n=(limit-cursor)/frame_size;
    if (n>frames) n=frames;
    for (unsigned i=0;i<n*info.channel;i++) {
        const uint8_t *p=decoded+cursor+width-2;
        samples[i]=(int16_t)(p[0]|p[1]<<8);
        cursor+=width;
    }
    decoded_frames+=n;
    return (int)n;
}

int codec_kbps(void)
{
    if (info.bitrate) return (info.bitrate+500)/1000;
    if (decoded_frames<info.sample_rate || !file) return 0;
    int64_t bytes=ftell(file)-(long)(end-start)-audio_start;
    return bytes>0 ? -(int)(bytes*8*info.sample_rate/(1000*decoded_frames)) : 0;
}
