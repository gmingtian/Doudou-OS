#pragma once
#include <M5GFX.h>
#include <cstdio>
#include <cstring>
#include <algorithm>

namespace artwork {
inline uint32_t be(const uint8_t *p) { return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | p[2]<<8 | p[3]; }
inline uint32_t syncsafe(const uint8_t *p) {return p[0]<<21 | p[1]<<14 | p[2]<<7 | p[3];}

// Expose a bounded view of an image inside a tag, without buffering the image in RAM.
class Image : public lgfx::DataWrapper {
    FILE *f;
    long begin, length, pos=0;
public:
    Image(FILE *file,long start,long len): f(file),begin(start),length(len) {seek(0);}
    int read(uint8_t *dst,uint32_t n) override {
        size_t got=fread(dst,1,std::min((long)n,length-pos),f); pos+=got; return got;
    }
    bool seek(uint32_t n) override { if (n>(uint32_t)length || fseek(f,begin+n,SEEK_SET)) return false; pos=n; return true; }
    void skip(int32_t n) override {seek(std::clamp(pos+n,0L,length));}
    int32_t tell() override {return pos;}
    void close() override {}
};

inline bool render(M5Canvas &tile,FILE *file,long start,long length) {
    if (length<24) return false;
    Image img(file,start,length);
    uint8_t h[24];
    if (img.read(h,sizeof h)!=sizeof h) return false;
    unsigned w=0,height=0;
    bool png=!memcmp(h,"\x89PNG\r\n\x1a\n",8);
    if (png) {w=be(h+16);height=be(h+20);}
    else if (h[0]==0xff && h[1]==0xd8) {
        img.seek(2);
        while (img.read(h,2)==2 && h[0]==0xff) {
            while (h[1]==0xff) if (img.read(h+1,1)!=1) return false;
            int marker=h[1];
            if (img.read(h,2)!=2) return false;
            int n=h[0]*256+h[1];
            if (n<2 || n-2>length-img.tell()) return false;
            if (marker==0xc0 || marker==0xc2) {
                if (img.read(h,5)!=5) return false;
                height=h[1]*256+h[2]; w=h[3]*256+h[4]; break;
            }
            img.skip(n-2);
        }
    }
    if (!w || !height || w>2048 || height>2048) return false;
    float scale=64.0f/std::max(w,height);
    int x=(64-w*scale)/2, y=(64-height*scale)/2;
    img.seek(0);
    return png ? tile.drawPng(&img,x,y,64,64,0,0,scale,scale) : tile.drawJpg(&img,x,y,64,64,0,0,scale,scale);
}

inline bool embedded(FILE *f,long length,M5Canvas &tile) {
    uint8_t h[16];
    if (fread(h,1,10,f)!=10) return false;
    if (!memcmp(h,"ID3",3) && (h[3]==3 || h[3]==4) && !(h[5]&0xc0)) {
        int version=h[3]; long end=std::min(length,10L+(long)syncsafe(h+6));
        while (ftell(f)+10<=end && fread(h,1,10,f)==10 && h[0]) {
            long n=version==4 ? syncsafe(h+4) : be(h+4);
            long at=ftell(f);
            if (n<=0 || n>end-at) break;
            long after=at+n;
            if (!memcmp(h,"APIC",4) && !h[9]) {
                int enc=fgetc(f);
                while (ftell(f)<after && fgetc(f)>0) {}
                fgetc(f); // Picture type.
                if (enc==0 || enc==3) { while(ftell(f)<after && fgetc(f)>0) {} }
                else { while(ftell(f)+2<=after && fread(h,1,2,f)==2 && (h[0]||h[1])) {} }
                long pos=ftell(f);
                if (render(tile,f,pos,after-pos)) return true;
            }
            fseek(f,after,SEEK_SET);
        }
    } else if (!memcmp(h,"fLaC",4)) {
        fseek(f,4,SEEK_SET);
        while (fread(h,1,4,f)==4) {
            bool last=h[0]&128; int kind=h[0]&127;
            long n=(h[1]<<16)|(h[2]<<8)|h[3], at=ftell(f);
            if (n>length-at) break;
            long end=at+n;
            if (kind==6 && n>=32) {
                fseek(f,4,SEEK_CUR); // Picture type, then length-prefixed MIME and description.
                for (int i=0;i<2;i++) {
                    if (ftell(f)+4>end || fread(h,1,4,f)!=4 || be(h)>(unsigned)(end-ftell(f))) return false;
                    fseek(f,be(h),SEEK_CUR);
                }
                if (ftell(f)+20>end || fseek(f,16,SEEK_CUR) || fread(h,1,4,f)!=4) return false;
                if (be(h)<=(unsigned)(end-ftell(f)) && render(tile,f,ftell(f),be(h))) return true;
            }
            if (last) break;
            fseek(f,end,SEEK_SET);
        }
    }
    return false;
}
inline bool load(M5Canvas &tile,const char *song,const char *base) {
    char path[536];
    for (const char *ext:{".jpg",".jpeg",".png","/cover.jpg","/cover.png"}) {
        if (*ext=='/') snprintf(path,sizeof path,"%.*s%s",int(strrchr(song,'/')-song),song,ext);
        else snprintf(path,sizeof path,"%s%s",base,ext);
        FILE *f=fopen(path,"rb");
        if (!f) continue;
        fseek(f,0,SEEK_END); long len=ftell(f);
        bool ok=render(tile,f,0,len); fclose(f);
        if (ok) return true;
    }
    FILE *f=fopen(song,"rb"); if (!f) return false;
    fseek(f,0,SEEK_END); long len=ftell(f); rewind(f);
    bool ok=embedded(f,len,tile); fclose(f); return ok;
}
}
