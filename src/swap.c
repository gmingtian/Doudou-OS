#include "swap.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits.h>
#include <stdlib.h>
#include <pthread.h>
#ifndef SWAP_ROOT
#define SWAP_ROOT "/sd"
#endif
#define DIRECTORY SWAP_ROOT "/.zomzz"
#define BACKING DIRECTORY "/INDEX.SWP"
enum {PAGE_SIZE=1024,HOT_FRAMES=2,EXTRA_FRAMES=4};
typedef struct {uint32_t number;uint64_t last;bool dirty;uint8_t data[PAGE_SIZE];} Frame;
static Frame hot[HOT_FRAMES],*extra;
static bool pool_initialized, compact;
static pthread_mutex_t page_lock=PTHREAD_MUTEX_INITIALIZER;
static FILE *file;
static uint64_t clock_tick;
static uint32_t disk_pages;
static SwapStats stats;
static const char signature[PAGE_SIZE]="zomzz volatile catalog pages / 1";

static bool open_file(void)
{
    if (file) return true;
    if (mkdir(DIRECTORY,0775) && errno!=EEXIST) return false;
    FILE *f=fopen(BACKING,"r+b");
    bool initialize=false;
    if (f) {
        setvbuf(f,NULL,_IONBF,0);
        char header[40];
        size_t n=fread(header,1,sizeof header,f);
        if (!n && feof(f)) {rewind(f);initialize=true;}
        else if (n!=sizeof header || memcmp(header,signature,sizeof header)) {
            fclose(f);return false;
        }
        // This boot rebuilds the catalogue. Ignore stale pages until written again.
    } else {
        if (errno!=ENOENT || !(f=fopen(BACKING,"w+b"))) return false;
        setvbuf(f,NULL,_IONBF,0);
        initialize=true;
    }
    if (initialize) {
        // FatFs commits the directory entry (including file length) on sync.
        // A device reset can otherwise leave behind an empty cache file.
        if (fwrite(signature,1,sizeof signature,f)!=sizeof signature || fflush(f) || fsync(fileno(f))) {
            fclose(f);return false;
        }
    }
    file=f;stats.disk_kib=1;return true;
}
static bool page_position(uint32_t number)
{
    uint64_t off=((uint64_t)number+1)*PAGE_SIZE;
    return off<=LONG_MAX && !fseek(file,(long)off,SEEK_SET);
}
static bool extend_to(uint32_t number)
{
    if (!open_file()) return false;
    static const uint8_t zero[PAGE_SIZE]={0};
    if (number>disk_pages) {
        if (!page_position(disk_pages)) return false;
        while (disk_pages<number) {
            if (fwrite(zero,1,PAGE_SIZE,file)!=PAGE_SIZE) return false;
            disk_pages++;
        }
    }
    return true;
}
static bool evict(Frame *frame)
{
    if (!frame->dirty) return true;
    if (!extend_to(frame->number)) return false;
    if (!page_position(frame->number) || fwrite(frame->data,1,PAGE_SIZE,file)!=PAGE_SIZE || fflush(file)) return false;
    if (frame->number==disk_pages) disk_pages++;
    stats.disk_kib=disk_pages+1;stats.writes++;frame->dirty=false;
    return true;
}
static bool compact_pool(void)
{
    if (compact) return true;
    for (unsigned i=0;i<HOT_FRAMES;i++) if (!evict(&hot[i])) return false;
    for (unsigned i=0;extra && i<EXTRA_FRAMES;i++) if (!evict(&extra[i])) return false;
    // Every dirty page is now durable. Only now drop the in-memory copies.
    free(extra);extra=NULL;
    memset(hot,0,sizeof hot);
    compact=true;
    return true;
}
bool swap_compact(void)
{
    pthread_mutex_lock(&page_lock);
    bool ok=compact_pool();
    pthread_mutex_unlock(&page_lock);
    return ok;
}

static Frame *get_frame(uint32_t number,bool overwrite)
{
    if (!pool_initialized && !compact) {
        extra=calloc(EXTRA_FRAMES,sizeof *extra);
        pool_initialized=true;
    }
    Frame *oldest=&hot[0];
    unsigned total=HOT_FRAMES+(extra?EXTRA_FRAMES:0);
    for(unsigned i=0;i<total;i++){
        Frame *f=i<HOT_FRAMES?&hot[i]:&extra[i-HOT_FRAMES];
        if(f->last && f->number==number) {f->last=++clock_tick;return f;}
        if(f->last<oldest->last) oldest=f;
    }
    if (!evict(oldest)) return NULL;
    oldest->last=0;
    if (!overwrite && number<disk_pages) {
        if (!page_position(number) || fread(oldest->data,1,PAGE_SIZE,file)!=PAGE_SIZE) return NULL;
        stats.reads++;
    } else memset(oldest->data,0,PAGE_SIZE);
    oldest->number=number;oldest->last=++clock_tick;
    return oldest;
}
// Aligned streaming I/O can use the receiver/prefetch buffer directly.
// Never bypass a resident (possibly dirty) partial page. Keep both hot
// frames available to the station list, lyrics and other random accesses.
static bool resident(uint32_t page)
{
    for(unsigned i=0;i<HOT_FRAMES;i++)
        if(hot[i].last && hot[i].number==page)return true;
    for(unsigned i=0;extra && i<EXTRA_FRAMES;i++)
        if(extra[i].last && extra[i].number==page)return true;
    return false;
}
static bool stream_pages(uint32_t page,unsigned pages,void *dst,const void *src)
{
    size_t len=pages*PAGE_SIZE;
    if(src){
        if(!extend_to(page) || !page_position(page) || fwrite(src,1,len,file)!=len || fflush(file))return false;
        if(disk_pages<page+pages)disk_pages=page+pages;
        stats.disk_kib=disk_pages+1;stats.writes+=pages;
    }else{
        if(!page_position(page) || fread(dst,1,len,file)!=len)return false;
        stats.reads+=pages;
    }
    return true;
}
static bool access_pages(unsigned region,uint32_t offset,void *dst,const void *src,size_t bytes)
{
    // Keep the first catalog pages near the header. Map the compressed
    // audio ring contiguously so writing one KiB does not extend six regions.
    enum { BASE=4*SWAP_REGIONS, PAGES=SWAP_STREAM_SIZE/PAGE_SIZE };
    if (region>SWAP_STREAM || bytes>UINT32_MAX-offset) return false;
    if (region==SWAP_STREAM && offset+bytes>SWAP_STREAM_SIZE) return false;
    size_t done=0;
    while (done<bytes) {
        unsigned pos=offset%PAGE_SIZE;
        size_t n=PAGE_SIZE-pos;if (n>bytes-done) n=bytes-done;
        uint32_t page=SWAP_REGIONS*(offset/PAGE_SIZE)+region;
        if(region==SWAP_STREAM)page=BASE+offset/PAGE_SIZE;
        else if(page>=BASE)page+=PAGES;
        if(region==SWAP_STREAM && n==PAGE_SIZE && !resident(page) && (src || page<disk_pages)){
            unsigned pages=1;
            if(bytes-done>=2*PAGE_SIZE && !resident(page+1) && (src || page+1<disk_pages))pages++;
            if(!stream_pages(page,pages,dst?(uint8_t*)dst+done:NULL,src?(const uint8_t*)src+done:NULL))return false;
            done+=pages*PAGE_SIZE;offset+=pages*PAGE_SIZE;
            continue;
        }
        Frame *f=get_frame(page,src && n==PAGE_SIZE);
        if (!f) return false;
        if (src) {memcpy(f->data+pos,(const uint8_t *)src+done,n);f->dirty=true;}
        else memcpy((uint8_t *)dst+done,f->data+pos,n);
        done+=n;offset+=n;
    }
    return true;
}
bool swap_read(unsigned r,uint32_t off,void *out,size_t n){
    pthread_mutex_lock(&page_lock);
    bool ok=access_pages(r,off,out,NULL,n);
    pthread_mutex_unlock(&page_lock);
    return ok;
}
bool swap_write(unsigned r,uint32_t off,const void *in,size_t n){
    pthread_mutex_lock(&page_lock);
    bool ok=access_pages(r,off,NULL,in,n);
    pthread_mutex_unlock(&page_lock);
    return ok;
}
void swap_stats(SwapStats *out){
    pthread_mutex_lock(&page_lock);
    *out=stats;
    out->resident_kib=HOT_FRAMES+(extra?EXTRA_FRAMES:0);
    pthread_mutex_unlock(&page_lock);
}
