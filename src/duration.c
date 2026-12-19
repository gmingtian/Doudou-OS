#include "duration.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <limits.h>
#include <stdbool.h>

static uint32_t be(const uint8_t *p){return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|p[2]<<8|p[3];}
static uint32_t le(const uint8_t *p){return (uint32_t)p[3]<<24|(uint32_t)p[2]<<16|p[1]<<8|p[0];}

static unsigned mp4(FILE *f,long end,bool moov)
{
    uint8_t b[36];
    while (ftell(f)+8<=end && fread(b,1,8,f)==8) {
        long at=ftell(f)-8;
        uint64_t n=be(b);
        bool container=!memcmp(b+4,"moov",4), movie=!memcmp(b+4,"mvhd",4);
        if (n==1) { if (fread(b,1,8,f)!=8 || be(b)) return 0; n=be(b+4); }
        if (!n) n=end-at;
        if (n<(uint64_t)(ftell(f)-at) || n>(uint64_t)(end-at)) return 0;
        if (!moov && container) return mp4(f,at+n,true);
        if (moov && movie && fread(b,1,32,f)==32) {
            int off=b[0]==1 ? 20 : 12;
            uint32_t rate=be(b+off);
            uint64_t t=b[0]==1 ? ((uint64_t)be(b+24)<<32)|be(b+28) : be(b+16);
            return rate && t<=UINT32_MAX ? 1000*t/rate : 0;
        }
        fseek(f,at+n,SEEK_SET);
    }
    return 0;
}

static unsigned ogg(FILE *f,long bytes)
{
    uint8_t h[128];
    size_t n=fread(h,1,sizeof h,f);
    unsigned rate=0,skip=0;
    for(size_t i=0;i+16<n;i++) {
        if (!memcmp(h+i,"OpusHead",8)) {rate=48000;skip=h[i+10]|h[i+11]<<8;break;}
        if (!memcmp(h+i,"\1vorbis",7)) {rate=le(h+i+12);break;}
    }
    if (!rate) return 0;
    fseek(f,bytes>66000 ? bytes-66000 : 0,SEEK_SET);
    unsigned window=0; uint64_t last=0;int c;
    while((c=fgetc(f))!=EOF) {
        window=window<<8|(unsigned)c;
        if (window!=0x4f676753 || fread(h,1,10,f)!=10) continue;
        uint64_t value=le(h+2)|(uint64_t)le(h+6)<<32;
        if (h[0]==0 && value!=UINT64_MAX) last=value;
        window=0;
    }
    return last>skip && last<=UINT32_MAX ? (last-skip)*1000/rate : 0;
}

static unsigned frame_stream(FILE *f,long bytes,bool aac)
{
    uint8_t h[10];
    if (fread(h,1,10,f)!=10) return 0;
    long at=0;
    if (!memcmp(h,"ID3",3)) at=10+(h[6]<<21)+(h[7]<<14)+(h[8]<<7)+h[9]+((h[5]&16)?10:0);
    uint64_t samples=0; unsigned rate=0; long unsynced=0;
    static const int aac_rates[]={96000,88200,64000,48000,44100,32000,24000,22050,16000,12000,11025,8000,7350};
    static const int mp3_rates[]={44100,48000,32000};
    static const int kb1[]={0,32,40,48,56,64,80,96,112,128,160,192,224,256,320};
    static const int kb2[]={0,8,16,24,32,40,48,56,64,80,96,112,128,144,160};
    while (at+7<=bytes && unsynced<8192) {
        fseek(f,at,SEEK_SET); if (fread(h,1,7,f)!=7) break;
        unsigned len=0,frames=0,hz=0;
        if (aac && h[0]==255 && (h[1]&0xf6)==0xf0 && ((h[2]>>2)&15)<13) {
            hz=aac_rates[(h[2]>>2)&15];frames=1024*((h[6]&3)+1);
            len=((h[3]&3)<<11)|(h[4]<<3)|(h[5]>>5);
        } else if (!aac && h[0]==255 && (h[1]&0xe6)==0xe2) {
            unsigned ver=(h[1]>>3)&3,idx=h[2]>>4,r=(h[2]>>2)&3;
            if (ver!=1 && r<3 && idx && idx<15) {
                hz=mp3_rates[r]/(ver==3?1:ver==2?2:4);
                frames=ver==3?1152:576;
                len=(ver==3?144000*kb1[idx]:72000*kb2[idx])/hz+((h[2]>>1)&1);
            }
        }
        if (len<7 || at+len>bytes) { at++;unsynced++;continue; }
        rate=hz;samples+=frames;at+=len;unsynced=0;
    }
    return rate ? samples*1000/rate : 0;
}

static bool mp3_hdr_parse(const uint8_t h[4],unsigned *ver_out,unsigned *hz_out,
                          unsigned *kbps_out,unsigned *spf_out,unsigned *len_out,bool *mono_out)
{
    static const int rates[]={44100,48000,32000};
    static const int kb1[]={0,32,40,48,56,64,80,96,112,128,160,192,224,256,320};
    static const int kb2[]={0,8,16,24,32,40,48,56,64,80,96,112,128,144,160};
    if (h[0]!=0xff || (h[1]&0xe0)!=0xe0) return false;
    unsigned ver=(h[1]>>3)&3, layer=(h[1]>>1)&3, idx=h[2]>>4, r=(h[2]>>2)&3;
    if (ver==1 || layer!=1 || !idx || idx>=15 || r>=3) return false;
    unsigned hz=rates[r]/(ver==3?1:ver==2?2:4);
    unsigned kbps=ver==3?kb1[idx]:kb2[idx];
    unsigned spf=ver==3?1152:576;
    unsigned len=(ver==3?144000u*kbps:72000u*kbps)/hz+((h[2]>>1)&1);
    if (len<24) return false;
    *ver_out=ver; *hz_out=hz; *kbps_out=kbps; *spf_out=spf; *len_out=len;
    *mono_out=((h[3]>>6)&3)==3;
    return true;
}

static unsigned mp3_duration_ms(FILE *f,long bytes,uint8_t *buf,size_t capacity)
{
    uint8_t h[10];
    if (fread(h,1,10,f)!=10) return 0;
    long start=0;
    if (!memcmp(h,"ID3",3) && h[3]>=2 && h[3]<=4 && !(h[5]&0x0f)) {
        long tag_size=10L+((long)(h[6]&0x7f)<<21)+((long)(h[7]&0x7f)<<14)+
                      ((long)(h[8]&0x7f)<<7)+(long)(h[9]&0x7f)+((h[5]&0x10)?10L:0L);
        if (tag_size>0 && tag_size<bytes) start=tag_size;
    }
    if (fseek(f,start,SEEK_SET)) return 0;
    // Read one sequential 4 KiB window instead of thousands of fseek()+fread(7) calls.
    size_t got=fread(buf,1,capacity,f);
    if (got<48) return 0;
    for (size_t off=0;off+4<=got;off++) {
        unsigned ver,hz,kbps,spf,len;
        bool mono;
        if (!mp3_hdr_parse(buf+off,&ver,&hz,&kbps,&spf,&len,&mono)) continue;
        // Prefer exact Xing/Info/VBRI frame count when present.
        size_t xing=off+4+(ver==3?(mono?17:32):(mono?9:17));
        if (xing+12<=got && (!memcmp(buf+xing,"Xing",4) || !memcmp(buf+xing,"Info",4))) {
            uint32_t flags=be(buf+xing+4);
            if (flags&1u) {
                uint32_t frames=be(buf+xing+8);
                if (frames) return (unsigned)((uint64_t)frames*spf*1000/hz);
            }
        }
        size_t vbri=off+36;
        if (vbri+18<=got && !memcmp(buf+vbri,"VBRI",4)) {
            uint32_t frames=be(buf+vbri+14);
            if (frames) return (unsigned)((uint64_t)frames*spf*1000/hz);
        }
        // Confirm a consecutive valid header to reject false sync bytes, then estimate CBR duration.
        if (off+len+4<=got) {
            unsigned v2,hz2,k2,s2,l2; bool m2;
            if (!mp3_hdr_parse(buf+off+len,&v2,&hz2,&k2,&s2,&l2,&m2) || v2!=ver || hz2!=hz) continue;
        }
        long first=start+(long)off;
        long audio_end=bytes;
        if (bytes>first+128 && !fseek(f,bytes-128,SEEK_SET)) {
            uint8_t tail[3];
            if (fread(tail,1,3,f)==3 && !memcmp(tail,"TAG",3)) audio_end=bytes-128;
        }
        long payload=audio_end-first;
        if (payload<=0 || !kbps) return 0;
        return (unsigned)((uint64_t)payload*8/kbps);
    }
    return 0;
}

unsigned media_duration_ms(const char *path)
{
    const char *ext=strrchr(path,'.');
    if (!ext) return 0;
    FILE *f=fopen(path,"rb"); if(!f) return 0;
    fseek(f,0,SEEK_END);long bytes=ftell(f);rewind(f);
    unsigned ms=0;uint8_t h[42];
    if (!strcasecmp(ext,".m4a")) ms=mp4(f,bytes,false);
    else if (!strcasecmp(ext,".ogg") || !strcasecmp(ext,".opus")) ms=ogg(f,bytes);
    else if (!strcasecmp(ext,".mp3")) {
        // The media worker has a 4 KiB stack including filesystem calls.
        // Duration is optional when Wi-Fi or the decoder needs the heap.
        enum { MP3_WINDOW=4096 };
        uint8_t *buf=malloc(MP3_WINDOW);
        if (buf) {
            ms=mp3_duration_ms(f,bytes,buf,MP3_WINDOW);
            free(buf);
        }
    }
    else if (!strcasecmp(ext,".aac")) ms=frame_stream(f,bytes,true);
    else if (!strcasecmp(ext,".flac") && fread(h,1,42,f)==42 && !memcmp(h,"fLaC",4) && !(h[4]&127)) {
        unsigned rate=h[18]<<12|h[19]<<4|h[20]>>4;
        uint64_t samples=(uint64_t)(h[21]&15)<<32|be(h+22);
        if (rate) ms=samples*1000/rate;
    } else if (!strcasecmp(ext,".wav") && fread(h,1,12,f)==12 && !memcmp(h+8,"WAVE",4)) {
        unsigned rate=0;
        while (fread(h,1,8,f)==8) {
            uint32_t n=le(h+4); long at=ftell(f);
            if (n>(uint32_t)(bytes-at)) break;
            if (!memcmp(h,"fmt ",4) && n>=16 && fread(h,1,16,f)==16) rate=le(h+8);
            else if (!memcmp(h,"data",4) && rate) {ms=(uint64_t)n*1000/rate;break;}
            fseek(f,at+n+(n&1),SEEK_SET);
        }
    }
    fclose(f);return ms;
}
