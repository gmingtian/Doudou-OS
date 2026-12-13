#include "duration.h"
#include <stdio.h>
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

unsigned media_duration_ms(const char *path)
{
    const char *ext=strrchr(path,'.');
    if (!ext) return 0;
    FILE *f=fopen(path,"rb"); if(!f) return 0;
    fseek(f,0,SEEK_END);long bytes=ftell(f);rewind(f);
    unsigned ms=0;uint8_t h[42];
    if (!strcasecmp(ext,".m4a")) ms=mp4(f,bytes,false);
    else if (!strcasecmp(ext,".ogg") || !strcasecmp(ext,".opus")) ms=ogg(f,bytes);
    else if (!strcasecmp(ext,".aac") || !strcasecmp(ext,".mp3")) ms=frame_stream(f,bytes,!strcasecmp(ext,".aac"));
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
