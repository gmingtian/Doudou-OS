#pragma once
#include <errno.h>
#include <unistd.h>

// Read an existing index at open and save progress at close. During playback
// mp3_note_playback uses only the decoder's existing cursor and frame count.
#ifndef MP3_CACHE_DIR
#define MP3_CACHE_ROOT "/sd/.zomzz"
#define MP3_CACHE_DIR MP3_CACHE_ROOT "/seek"
#endif

typedef struct {
    char *source;
    char name[sizeof MP3_CACHE_DIR+24];
    uint32_t saved, signature;
    off_t size;
    time_t modified;
} Mp3Cache;

// Store just the used offsets, never the live scanner or decoder state.
// The format version fixes MP3_POINTS, MP3_SPACING and the frame convention.
typedef struct {
    uint32_t magic, signature, frames, frontier, checksum;
} Mp3CacheHeader;
enum { MP3_CACHE_V1=0x3149504d };

static uint32_t mp3_hash(uint32_t h,const void *data,size_t bytes)
{
    const uint8_t *p=data;
    while (bytes--) h=(h^*p++)*16777619u;
    return h;
}

static uint32_t mp3_checksum(const Mp3CacheHeader *header,const uint32_t *offsets,size_t bytes)
{
    uint32_t h=mp3_hash(2166136261u,header,offsetof(Mp3CacheHeader,checksum));
    return mp3_hash(h,offsets,bytes);
}

static bool mp3_load_points(FILE *f,Mp3Index *idx,const drmp3 *d,uint32_t signature)
{
    Mp3CacheHeader header;
    if (fread(&header,1,sizeof header,f)!=sizeof header || header.magic!=MP3_CACHE_V1 ||
        header.signature!=signature || !header.frames || header.frontier<=d->streamStartOffset ||
        header.frontier>d->streamLength ||
        header.frames>(header.frontier-d->streamStartOffset)/4) return false;
    uint64_t samples=(uint64_t)header.frames*idx->spf;
    if (d->totalPCMFrameCount!=UINT64_MAX &&
        (samples>d->totalPCMFrameCount ||
         (header.frontier==d->streamLength && samples!=d->totalPCMFrameCount))) return false;

    uint32_t spacing=MP3_SPACING;
    while (header.frames/spacing>=MP3_POINTS) spacing*=2;
    unsigned count=header.frames/spacing+1;
    size_t bytes=count*sizeof idx->offsets[0];
    if (fread(idx->offsets,1,bytes,f)!=bytes || fgetc(f)!=EOF || ferror(f) ||
        mp3_checksum(&header,idx->offsets,bytes)!=header.checksum ||
        idx->offsets[0]!=d->streamStartOffset) return false;
    for (unsigned i=1;i<count;i++)
        if (idx->offsets[i]<=idx->offsets[i-1] || idx->offsets[i]>header.frontier) return false;
    if ((header.frames%spacing==0)!=(idx->offsets[count-1]==header.frontier)) return false;
    idx->spacing=spacing;
    idx->indexed=header.frames;
    idx->frontier=header.frontier;
    return true;
}

static void mp3_cache_open(Mp3Cache *cache,Mp3Index *idx,drmp3 *d,const char *path)
{
    struct stat st;
    if (idx->disabled || d->streamLength>LONG_MAX || stat(path,&st) || st.st_size<=0) return;
    uint64_t key=UINT64_C(14695981039346656037);
    for (const uint8_t *p=(const uint8_t *)path;*p;p++) key=(key^*p)*UINT64_C(1099511628211);
    snprintf(cache->name,sizeof cache->name,MP3_CACHE_DIR "/%016llx.idx",(unsigned long long)key);

    // FAT timestamps alone are too coarse. Fingerprint the compressed audio
    // dr_mp3 already read at open, without doing a separate pass over the file.
    uint64_t identity[]={key,st.st_size,st.st_mtime,d->streamStartOffset,d->streamLength,
                         d->sampleRate,d->channels,d->totalPCMFrameCount,d->delayInPCMFrames,d->paddingInPCMFrames};
    uint32_t sig=mp3_hash(2166136261u,identity,sizeof identity);
    cache->signature=mp3_hash(sig,d->pData+d->dataConsumed,d->dataSize<4096?d->dataSize:4096);
    FILE *f=fopen(cache->name,"rb");
    if (f) {
        bool valid=mp3_load_points(f,idx,d,cache->signature);
        fclose(f);
        if (!valid) mp3_index_init(idx,d);
        else if (idx->frontier==d->streamLength) {
            d->totalPCMFrameCount=(uint64_t)idx->indexed*idx->spf;
            return;
        }
    }
    cache->source=strdup(path);
    cache->size=st.st_size;
    cache->modified=st.st_mtime;
    cache->saved=idx->frontier;
}

static void mp3_save_points(const Mp3Cache *cache,const Mp3Index *idx)
{
    struct stat st;
    if (stat(cache->source,&st) || st.st_size!=cache->size || st.st_mtime!=cache->modified) return;
#ifdef MP3_CACHE_ROOT
    if (mkdir(MP3_CACHE_ROOT,0775) && errno!=EEXIST) return;
#endif
    if (mkdir(MP3_CACHE_DIR,0775) && errno!=EEXIST) return;
    char temp[sizeof cache->name+4];
    snprintf(temp,sizeof temp,"%s.tmp",cache->name);
    FILE *f=fopen(temp,"wb");
    if (!f) return;
    size_t bytes=(idx->indexed/idx->spacing+1)*sizeof idx->offsets[0];
    Mp3CacheHeader header={MP3_CACHE_V1,cache->signature,idx->indexed,idx->frontier,0};
    header.checksum=mp3_checksum(&header,idx->offsets,bytes);
    bool ok=fwrite(&header,1,sizeof header,f)==sizeof header &&
            fwrite(idx->offsets,1,bytes,f)==bytes && !fflush(f) && !fsync(fileno(f));
    if (fclose(f)) ok=false;
    // FatFs cannot rename over an existing file. Only replace a stale or
    // partial record after the new one has been fully written and closed.
    if (ok && (!rename(temp,cache->name) ||
        (errno==EEXIST && !unlink(cache->name) && !rename(temp,cache->name)))) return;
    unlink(temp);
}

static void mp3_cache_close(Mp3Cache *cache,const Mp3Index *idx,const drmp3 *d,bool save)
{
    if (!cache->source) return;
    bool complete=idx->frontier==d->streamLength;
    uint64_t samples=(uint64_t)idx->indexed*idx->spf;
    // Keep useful progress on a track switch, but don't write for every
    // briefly auditioned song or rewrite a cache on an unchanged replay.
    if (save && !idx->disabled && idx->indexed &&
        (complete || idx->frontier-cache->saved>=512*1024) &&
        (d->totalPCMFrameCount==UINT64_MAX || (complete?samples==d->totalPCMFrameCount:samples<d->totalPCMFrameCount))) {
        mp3_save_points(cache,idx);
    }
    free(cache->source);
    memset(cache,0,sizeof *cache);
}
