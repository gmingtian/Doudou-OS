#include "track.h"
#include "radio.h"
#include "esp_aac_dec.h"
#include "formats.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <limits.h>
#include <sys/stat.h>
#include <errno.h>
// Keep each MP3 allocation within 16 KiB even on a fragmented heap.
// Refill in batches after roughly half the compressed buffer is consumed.
#define DRMP3_SPLIT_SCRATCH
#define DRMP3_DATA_CHUNK_SIZE (16 * 1024)
#define DRMP3_MIN_DATA_CHUNK_SIZE (8 * 1024)
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_SIMD
// Let the player handle fallback in small, cancellable batches.
#define DRMP3_NO_SEEK_TABLE_FALLBACK
#include "vendor/dr_mp3.h"
#include "mp3_seek.h"
#include "mp3_cache.h"
#include "resample_44100.h"
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_SIMD
#define DR_FLAC_NO_OGG
#define DR_FLAC_NO_WCHAR
#include "vendor/dr_flac.h"

static FILE *wav;
static drmp3 *mp3;
static Mp3Index mp3_index;
static Mp3Cache mp3_cache;
static bool mp3_end;
static drflac *flac;
static bool flac_end;
static int flac_bitrate;
static bool other;
static uint32_t wav_bytes;
static long wav_start;
static bool mp3_open;
static uint32_t remaining;
static unsigned channels, rate, phase;
static int16_t input[512*2], previous[2], next[2];
static size_t available, offset;
static bool primed, final_frame, failed;
static TrackOpenError open_error;
static unsigned left_pad, right_pad, window_head;
static int16_t window[2*SRC_TAPS][2];

bool track_loaded(void) { return wav || mp3_open || flac || other; }

TrackOpenError track_open_error(void) { return open_error; }

// ESP-IDF's allocator does not reliably set errno for a failed allocation.
static void *mp3_alloc(size_t size,void *user)
{
    void *p=malloc(size);
    if (!p) open_error=TRACK_OPEN_MEMORY;
    return p;
}

static void *mp3_resize(void *ptr,size_t size,void *user)
{
    void *p=realloc(ptr,size);
    if (!p) open_error=TRACK_OPEN_MEMORY;
    return p;
}

static void mp3_free(void *ptr,void *user) { free(ptr); }

void track_close(void)
{
    if (wav) fclose(wav);
    if (flac) drflac_close(flac);
    flac=NULL;flac_end=false;flac_bitrate=0;
    if (mp3_open) {
        mp3_cache_close(&mp3_cache,&mp3_index,mp3,!failed);
        drmp3_uninit(mp3);
    }
    free(mp3); mp3=NULL;
    if (other) codec_close();
    other=false;
    wav=NULL;
    mp3_open=mp3_end=primed=final_frame=failed=false;
    left_pad=SRC_LEFT;
    offset=available=phase=0;
}
bool track_open(const char *path)
{
    track_close();
    open_error=TRACK_OPEN_OK;
    errno=0;
    const char *suffix=strrchr(path,'.');
    if (suffix && !strcasecmp(suffix,".flac")) {
        flac=drflac_open_file(path,NULL);
        if (flac && flac->channels<=2 && flac->sampleRate>=8000 && flac->sampleRate<=96000) {
            channels=flac->channels;rate=flac->sampleRate;
            struct stat st;
            if (flac->totalPCMFrameCount && !stat(path,&st) && st.st_size>0 &&
                (uint64_t)st.st_size>flac->firstFLACFramePosInBytes) {
                uint64_t bytes=(uint64_t)st.st_size-flac->firstFLACFramePosInBytes;
                flac_bitrate=-(int)(bytes*8*rate/(flac->totalPCMFrameCount*1000));
            }
            return true;
        }
        if (flac) drflac_close(flac);
        flac=NULL;
    }
    if (suffix && !strcasecmp(suffix,".mp3")) {
        const drmp3_allocation_callbacks alloc={NULL,mp3_alloc,mp3_resize,mp3_free};
        mp3=mp3_alloc(sizeof *mp3,NULL);
        if (!mp3) return false;
        mp3_open=drmp3_init_file(mp3,path,&alloc);
        if (!mp3_open) {
            if (open_error!=TRACK_OPEN_MEMORY) {
                if (errno==ENOMEM) open_error=TRACK_OPEN_MEMORY;
                else if (!mp3->onRead || errno==EIO) open_error=TRACK_OPEN_FILE;
                else open_error=TRACK_OPEN_FORMAT;
            }
            free(mp3);mp3=NULL;
            return false;
        }
        rate=mp3->sampleRate;
        channels=mp3->channels;
        if ((channels==1 || channels==2) && rate>=8000 && rate<=48000) {
            mp3_index_init(&mp3_index,mp3);
            mp3_cache_open(&mp3_cache,&mp3_index,mp3,path);
            return true;
        }
        open_error=TRACK_OPEN_FORMAT;
        drmp3_uninit(mp3);
        mp3_open=false;free(mp3);mp3=NULL;
        return false;
    }
    if (suffix && !strcasecmp(suffix,".wav")) {
        wav=fopen(path,"rb");
        if (wav && wav_data(wav,&remaining,&rate,&channels)) {
            wav_bytes=remaining;
            wav_start=ftell(wav);
            return true;
        }
        if (wav) fclose(wav);
        wav=NULL;
    }
    other=codec_open(path,&rate,&channels);
    if (!other) {
        if (errno==ENOMEM) open_error=TRACK_OPEN_MEMORY;
        else if (errno==ENOENT || errno==EIO || errno==EMFILE || errno==ENFILE) open_error=TRACK_OPEN_FILE;
        else open_error=TRACK_OPEN_FORMAT;
    }
    return other;
}

static bool next_frame(int16_t frame[2])
{
    if (offset==available) {
        offset=0;
        if (other) {
            int n=codec_read(input,512);
            if (n<0) { failed=true; available=0; return false; }
            available=(unsigned)n;
        } else if (flac) {
            available=flac_end?0:drflac_read_pcm_frames_s16(flac,512,input);
            if (!available && !flac_end && flac->currentPCMFrame<flac->totalPCMFrameCount) failed=true;
        } else if (mp3_open) {
            available=mp3_end?0:drmp3_read_pcm_frames_s16(mp3,512,input);
            if (available) mp3_note_playback(&mp3_index,mp3);
        } else {
            size_t bytes=512*channels*sizeof(int16_t);
            if (remaining<bytes) bytes=remaining;
            available=fread(input,1,bytes,wav);
            if (available!=bytes) { failed=true; available=0; }
            remaining-=available;
            available/=channels*sizeof(int16_t);
        }
        if (!available) return false;
    }
    frame[0]=input[offset*channels];
    frame[1]=input[offset*channels+channels-1];
    offset++;
    return true;
}

static void mix_stereo(int16_t *out,const int16_t a[2],const int16_t b[2],int32_t weight)
{
    if (!weight) {out[0]=a[0];out[1]=a[1];return;}
    // Fixed-point 1/48000 approximation: weight in [1, 47999] -> frac in [1, 65534].
    int32_t frac=(int32_t)(((uint32_t)weight*89479u)>>16);
    int32_t inv=65536-frac;
    for(int ch=0;ch<2;ch++)out[ch]=(int16_t)((inv*(int32_t)a[ch]+frac*(int32_t)b[ch])>>16);
}

// Duplicate the window in memory so each FIR pass reads contiguous samples,
// including at wraparound. Extend the edge samples only at the file ends.
static void append_sample(void)
{
    int16_t *sample=window[window_head];
    if (right_pad || !next_frame(sample)) {
        memcpy(sample,window[window_head+SRC_TAPS-1],sizeof window[0]);
        right_pad++;
    }
    memcpy(window[window_head+SRC_TAPS],sample,sizeof window[0]);
    window_head=(window_head+1)%SRC_TAPS;
}

static int read_44100(int16_t *out,size_t frames)
{
    if (!primed) {
        if (!next_frame(window[0])) return failed?-1:0;
        for (unsigned i=1;i<=left_pad;i++) memcpy(window[i],window[0],sizeof window[0]);
        memcpy(window+SRC_TAPS,window,(left_pad+1)*sizeof window[0]);
        right_pad=0;
        window_head=left_pad+1;
        while (window_head) append_sample();
        primed=true;
    }
    size_t n=0;
    while (n<frames && right_pad<SRC_TAPS-SRC_LEFT) {
        if (out) resample_44100(out+2*n,window+window_head,phase);
        n++;
        phase+=44100;
        if (phase>=48000) {
            phase-=48000;
            append_sample();
        }
    }
    return (int)n;
}

int track_read(int16_t *out, size_t frames)
{
    if (!track_loaded() || failed) return -1;
    if (mp3_open && mp3_index.scanning && !mp3_cancel_scan(&mp3_index,mp3)) {
        failed=true;
        return -1;
    }
    if (rate==44100) return read_44100(out,frames);
    if (!primed) {
        if (!next_frame(previous)) return failed ? -1 : 0;
        if (!next_frame(next)) { memcpy(next,previous,sizeof next); final_frame=true; }
        primed=true;
    }
    size_t n=0;
    if (rate==48000 && phase==0) {
        while (n<frames) {
            if (out) {out[2*n]=previous[0];out[2*n+1]=previous[1];}
            n++;
            if (final_frame) { primed=false; return (int)n; }
            memcpy(previous,next,sizeof next);
            if (!next_frame(next)) { memcpy(next,previous,sizeof next); final_frame=true; }
        }
        return (int)n;
    }
    while (n<frames) {
        if(out)mix_stereo(out+2*n,previous,next,phase);
        n++;
        phase+=rate;
        while (phase>=48000) {
            phase-=48000;
            if (final_frame) { primed=false; return (int)n; }
            memcpy(previous,next,sizeof next);
            if (!next_frame(next)) { memcpy(next,previous,sizeof next); final_frame=true; }
        }
    }
    return (int)n;
}

// Include the filter's real input history so a seek matches continuous play.
static uint64_t seek_input(uint64_t target)
{
    uint64_t native=target*rate/48000;
    if (rate!=44100) return native;
    return native>SRC_LEFT?native-SRC_LEFT:0;
}

bool track_prepare_seek(uint64_t target)
{
    return !mp3_open || mp3_scan_step(&mp3_index,mp3,seek_input(target));
}

bool track_seek(uint64_t target,uint64_t *position)
{
    if ((!wav || wav_start<0) && !flac && !mp3_open) return false;
    unsigned stride=channels*sizeof(int16_t);
    uint64_t length=flac?flac->totalPCMFrameCount:wav_bytes/stride;
    if (mp3_open) {
        // The player prepares incrementally. Also allow synchronous callers.
        while (!track_prepare_seek(target)) {}
        uint64_t trim=mp3->delayInPCMFrames+mp3->paddingInPCMFrames;
        length=mp3->totalPCMFrameCount!=UINT64_MAX && mp3->totalPCMFrameCount>trim?
               mp3->totalPCMFrameCount-trim:0;
    }
    uint64_t duration=(length*48000+rate-1)/rate;
    if (duration && target>duration) target=duration;
    bool end=duration && target==duration;
    uint64_t native=end?length:seek_input(target);
    if (mp3_open) {
        if (!end && native && mp3_index.disabled) {
            if (!mp3_cancel_scan(&mp3_index,mp3)) failed=true;
            return false;
        }
        if (!end && !mp3_position(&mp3_index,mp3,native)) {
            // A failed decoder seek may already have invalidated its PCM and
            // compressed buffers. Restart the sequential fallback from zero.
            mp3_index.disabled=true;
            mp3_index.scanning=mp3_index.borrowed=false;
            failed=!drmp3_seek_to_pcm_frame(mp3,0);
            mp3_end=primed=final_frame=false;
            offset=available=phase=0;
            left_pad=SRC_LEFT;
            *position=0;
            return false;
        }
        mp3_end=end;
        if (!end) mp3_note_playback(&mp3_index,mp3);
    } else if (flac) {
        if (!end && !drflac_seek_to_pcm_frame(flac,native)) return false;
        flac_end=end;
    } else {
        uint64_t bytes=native*stride;
        if (bytes>wav_bytes) bytes=wav_bytes;
        if (bytes>(uint64_t)(LONG_MAX-wav_start) || fseek(wav,wav_start+(long)bytes,SEEK_SET)) return false;
        remaining=wav_bytes-(uint32_t)bytes;
    }
    offset=available=0;phase=target*rate%48000;
    if (rate==44100) left_pad=SRC_LEFT-(target*rate/48000-native);
    primed=final_frame=failed=false;
    *position=target;
    return true;
}

int track_progress(void)
{
    if (other) return codec_progress();
    if (wav && wav_bytes) return (uint64_t)(wav_bytes-remaining)*1000/wav_bytes;
    if (mp3_open && mp3->streamLength) return mp3->streamCursor*1000/mp3->streamLength;
    return 0;
}

int track_kbps(void)
{
    if (flac) return flac_bitrate;
    if (other) return codec_kbps();
    if (wav) return (rate*channels*16+500)/1000;
    if (mp3_open && mp3->decoder.header[0]==0xff) return drmp3_hdr_bitrate_kbps(mp3->decoder.header);
    return 0;
}

unsigned track_duration(void)
{
    if (flac) return flac->totalPCMFrameCount*1000/rate;
    if (wav && channels && rate) return (uint64_t)wav_bytes*1000/(2*channels*rate);
    if (mp3_open && mp3->totalPCMFrameCount!=UINT64_MAX && rate) {
        uint64_t trim=mp3->delayInPCMFrames+mp3->paddingInPCMFrames;
        if (mp3->totalPCMFrameCount>trim) return (mp3->totalPCMFrameCount-trim)*1000/rate;
    }
    return 0;
}

// Live MP3 and AAC frames arrive in fragments. Keep the bit reservoir and resampling
// phase across both network reads and output blocks, including starvation.
struct LiveAudio {
    drmp3dec *codec;
    void *aac;

    // Local playback is suspended. Its input buffer holds live frame bytes.
    int16_t decoded[1152*2],previous[2];
    size_t buffered,pos,frames,unsynced;
    unsigned rate,channels,phase;
    int kbps;
    bool primed;
};
// Reserve the two buffers before Wi-Fi and TLS fragment internal SRAM.
LiveAudio *live_audio_create(bool aac)
{
    LiveAudio *d=calloc(1,sizeof *d);
    if(!d)return NULL;
    if(aac){
        esp_aac_dec_cfg_t cfg=ESP_AAC_DEC_CONFIG_DEFAULT();
        if(esp_aac_dec_open(&cfg,sizeof cfg,&d->aac)==ESP_AUDIO_ERR_OK)return d;
    }else if((d->codec=calloc(1,sizeof *d->codec))){
        d->codec->scratch=malloc(sizeof *d->codec->scratch);
        if(d->codec->scratch)return d;
        free(d->codec);
    }
    free(d);return NULL;
}
void live_audio_reset(LiveAudio *d)
{
    drmp3dec *codec=d->codec;
    void *aac=d->aac;
    if(codec){
        drmp3dec_scratch *scratch=codec->scratch;
        memset(codec,0,sizeof *codec);
        codec->scratch=scratch;
    }
    if(aac)esp_aac_dec_reset(aac);
    memset(d,0,sizeof *d);
    d->codec=codec;d->aac=aac;
}
void live_audio_free(LiveAudio *d)
{
    if(d && d->aac)esp_aac_dec_close(d->aac);
    if(d && d->codec){free(d->codec->scratch);free(d->codec);}
    free(d);
}
int live_audio_kbps(const LiveAudio *d){return d?d->kbps:0;}

// Qingting AAC segments are consecutive ADTS frames. Preserve the AAC
// filter state and interpolation phase across HTTP segment boundaries.
static int aac_frame(LiveAudio *d,RadioPull pull,void *ctx)
{
    uint8_t *h=(uint8_t*)input;
    d->buffered+=pull(ctx,h+d->buffered,sizeof input-d->buffered);
    if(d->buffered<7)return 0;
    unsigned bytes=((h[3]&3)<<11)|(h[4]<<3)|(h[5]>>5);
    if(h[0]!=255 || (h[1]&0xf6)!=0xf0 || bytes<7 || bytes>sizeof input || (h[6]&3))return -1;
    if(d->buffered<bytes)return 0;
    esp_audio_dec_in_raw_t in={.buffer=h,.len=bytes};
    esp_audio_dec_out_frame_t pcm={.buffer=(uint8_t*)d->decoded,.len=sizeof d->decoded};
    esp_audio_dec_info_t info={0};
    if(esp_aac_dec_decode(d->aac,&in,&pcm,&info)!=ESP_AUDIO_ERR_OK ||
       in.consumed!=bytes || !pcm.decoded_size || pcm.decoded_size>sizeof d->decoded ||
       info.bits_per_sample!=16 || info.sample_rate<8000 || info.sample_rate>48000 ||
       (info.channel!=1 && info.channel!=2) || pcm.decoded_size%(2*info.channel))return -1;
    d->buffered-=bytes;memmove(h,h+bytes,d->buffered);
    if(d->rate!=info.sample_rate){d->primed=false;d->phase=0;}
    d->rate=info.sample_rate;d->channels=info.channel;d->kbps=64;
    d->pos=0;d->frames=pcm.decoded_size/(2*info.channel);
    return 1;
}
static int live_frame(LiveAudio *d,RadioPull pull,void *ctx)
{
    uint8_t *encoded=(uint8_t*)input;
    for(unsigned attempt=0;attempt<8;attempt++){
        d->buffered+=pull(ctx,encoded+d->buffered,sizeof input-d->buffered);
        size_t skip=0;
        while(skip+4<=d->buffered){
            const uint8_t *h=encoded+skip;
            if(drmp3_hdr_valid(h) && DRMP3_HDR_GET_LAYER(h)==1 && drmp3_hdr_bitrate_kbps(h))break;
            skip++;
        }
        if(skip){d->buffered-=skip;memmove(encoded,encoded+skip,d->buffered);d->unsynced+=skip;}
        if(d->unsynced>32768)return -1;
        if(d->buffered<4)return 0;
        unsigned bytes=drmp3_hdr_frame_bytes(encoded,0)+drmp3_hdr_padding(encoded);
        if(bytes<4 || bytes>sizeof input)return -1;
        if(d->buffered<bytes){if(skip)continue;return 0;}
        drmp3dec_frame_info info={0};
        int frames=drmp3dec_decode_frame(d->codec,encoded,bytes,d->decoded,&info);
        d->buffered-=bytes;memmove(encoded,encoded+bytes,d->buffered);
        if(frames<=0){d->unsynced+=bytes;continue;}
        if(info.sample_rate<8000 || info.sample_rate>48000 || (info.channels!=1 && info.channels!=2))return -1;
        if(d->rate!=(unsigned)info.sample_rate){d->primed=false;d->phase=0;}
        d->rate=info.sample_rate;d->channels=info.channels;d->kbps=info.bitrate_kbps;
        d->pos=0;d->frames=frames;d->unsynced=0;return 1;
    }
    return 0;
}
int live_audio_read(LiveAudio *d,RadioPull pull,void *ctx,int16_t *out,size_t frames)
{
    size_t n=0;
    while(n<frames){
        if(d->pos==d->frames){
            int result=d->aac?aac_frame(d,pull,ctx):live_frame(d,pull,ctx);
            if(result<=0)return n?(int)n:result;
        }
        const int16_t *p=d->decoded+d->pos*d->channels;
        int16_t sample[2]={p[0],p[d->channels-1]};
        if(!d->primed){memcpy(d->previous,sample,sizeof sample);d->primed=true;d->pos++;continue;}
        mix_stereo(out+2*n,d->previous,sample,d->phase);n++;
        d->phase+=d->rate;
        if(d->phase>=48000){d->phase-=48000;memcpy(d->previous,sample,sizeof sample);d->pos++;}
    }
    return n;
}
