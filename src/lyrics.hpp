#pragma once
#include "swap.h"
#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>

struct Lyrics {
    struct Cue {int32_t ms, text;};
    static constexpr int max_cues=384;
    int count=0, offset=0, active_ms=INT_MIN;

    void load(const char *path) {
        if (source) fclose(source);
        free(fallback);fallback=nullptr;
        count=offset=0;active=-1;active_ms=INT_MIN;next_ms=INT_MIN;
        for (auto &line:visible) line.index=-1;
        source=path?fopen(path,"rb"):nullptr;
        if (!source || build_index()) return;
        // A read-only or full card can still supply the original LRC.
        fallback=static_cast<Cue*>(malloc(max_cues*sizeof(Cue)));
        count=offset=0;
        if (fallback && !fseek(source,0,SEEK_SET) && build_index()) return;
        free(fallback);fallback=nullptr;count=0;
    }

    int current(unsigned ms) {
        if (!count) return -1;
        int64_t t=(int64_t)ms+offset;
        if (active_ms<=t && t<next_ms) return active;
        int lo=0,hi=count;
        Cue cue;
        while (lo<hi) {
            int mid=lo+(hi-lo)/2;
            if (!read(mid,&cue,1)) return -1;
            if (cue.ms<=t) lo=mid+1;
            else hi=mid;
        }
        int begin=INT_MIN,end=INT_MAX;
        if (lo>0) {if (!read(lo-1,&cue,1)) return -1;begin=cue.ms;}
        if (lo<count) {if (!read(lo,&cue,1)) return -1;end=cue.ms;}
        active_ms=begin;next_ms=end;active=lo-1;
        return active;
    }

    // Position within the timed line, independent of redraw rate and wall time.
    int shift(int hidden,unsigned ms,unsigned total_ms) const {
        if (active<0 || hidden<=0) return 0;
        const int64_t elapsed=(int64_t)ms+offset-active_ms;
        if (elapsed<=0) return 0;
        int64_t span=(int64_t)next_ms-active_ms;
        if (next_ms==INT_MAX) {
            // An untimed outro must not stretch the last line indefinitely.
            span=std::max(3000,hidden*30+800);
            int64_t remaining=(int64_t)total_ms+offset-active_ms;
            if(total_ms && remaining>0) span=std::min(span,remaining);
        }
        int64_t hold=std::min<int64_t>(450,span/8);
        if(elapsed<=hold)return 0;
        if(elapsed>=span-hold)return hidden;
        return (int)((elapsed-hold)*hidden/(span-2*hold));
    }

    const char *at(int i) {
        if (i<0 || i>=count || !source) return "";
        Line &line=visible[i%3];
        if (line.index!=i) {
            Cue cue;
            if (!read(i,&cue,1) || fseek(source,cue.text,SEEK_SET)) return "";
            line.text[0]=0;
            if (fgets(line.text,sizeof line.text,source))
                line.text[strcspn(line.text,"\r\n")]=0;
            line.index=i;
        }
        return line.text;
    }
private:
    FILE *source=nullptr;
    Cue *fallback=nullptr;
    int active=-1,next_ms=INT_MIN;
    struct Line {int index=-1;char text[512]{};} visible[3];

    bool read(int i,Cue *out,int n) {
        if (!fallback) return swap_read(SWAP_LYRICS,i*sizeof(Cue),out,n*sizeof(Cue));
        memcpy(out,fallback+i,n*sizeof(Cue));return true;
    }
    bool write(int i,const Cue *in,int n) {
        if (!fallback) return swap_write(SWAP_LYRICS,i*sizeof(Cue),in,n*sizeof(Cue));
        memcpy(fallback+i,in,n*sizeof(Cue));return true;
    }
    bool insert(Cue cue) {
        // Ordinary LRC files are chronological. Move only entries following
        // an out-of-order timestamp, preserving the order of equal timestamps.
        int pos=count;
        Cue batch[16];
        while (pos>0) {
            int n=std::min(pos,16);
            if (!read(pos-n,batch,n)) return false;
            int j=n;
            while (j>0 && batch[j-1].ms>cue.ms) j--;
            if (j<n && !write(pos-n+j+1,batch+j,n-j)) return false;
            pos-=n-j;
            if (j>0) break;
        }
        if (!write(pos,&cue,1)) return false;
        count++;return true;
    }
    bool build_index() {
        char line[512];
        long pos;
        while ((pos=ftell(source))>=0 && fgets(line,sizeof line,source)) {
            char *p=line;
            if (!strncmp(p,"\xef\xbb\xbf",3)) p+=3;
            if (!strncmp(p,"[offset:",8)) {offset=std::clamp(atoi(p+8),-600000,600000);continue;}
            int times[sizeof line/5+1],n=0; // Shortest timestamp is [0:0].
            while (*p=='[' && count+n<max_cues) {
                char *end=strchr(p,']');
                int min=0,sec=0,consumed=0;
                if (!end || sscanf(p,"[%d:%d%n",&min,&sec,&consumed)!=2 ||
                    min<0 || min>999 || sec<0 || sec>=60) break;
                const char *frac=p+consumed;
                int ms=0;
                if (*frac=='.') {
                    int scale=100;
                    for (++frac;frac<end && isdigit((unsigned char)*frac);++frac) {
                        ms+=(*frac-'0')*scale;scale/=10;
                    }
                }
                if (frac!=end) break;
                times[n++]=(min*60+sec)*1000+ms;p=end+1;
            }
            if (pos>INT32_MAX-(p-line)) return false;
            for (int i=0;i<n;i++)
                if (!insert({times[i],static_cast<int32_t>(pos+(p-line))})) return false;
        }
        return pos>=0 && !ferror(source);
    }
};
