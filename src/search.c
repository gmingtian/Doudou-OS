#include "search.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>

static const char mandarin[] =
#include "mandarin.inc"
;

static uint32_t next_char(const unsigned char **cursor,const unsigned char *end)
{
    const unsigned char *s=*cursor;
    uint32_t cp=*s++;
    if (cp>=128) {
        int n=cp>=0xf0?3:cp>=0xe0?2:cp>=0xc2?1:0;
        cp=n ? cp & ((1u<<(6-n))-1u) : 0;
        for (int i=0;i<n;i++) {
            if (s>=end || (*s&0xc0)!=0x80) {cp=0;break;}
            cp=(cp<<6)|(*s++&63);
        }
    }
    *cursor=s;
    return cp;
}

static bool matches(const char *leaf,const unsigned char *end,const char *query)
{
    const unsigned char *p=(const unsigned char *)leaf;
    char full[256],short_name[256];
    size_t a=0,b=0;
    bool in_word=false;
    while (p<end && a<sizeof full-1) {
        uint32_t c=next_char(&p,end);
        if (c>=0x3400 && c<=0x9fff) {
            char initial=mandarin[c-0x3400];
            if (initial!='.') {full[a++]=initial;short_name[b++]=initial;}
            in_word=false;
        } else {
            if (c>='A' && c<='Z') c+=32;
            if ((c>='a' && c<='z') || (c>='0' && c<='9')) {
                full[a++]=(char)c;
                if (!in_word) short_name[b++]=(char)c;
                in_word=true;
            } else in_word=false;
        }
    }
    full[a]=short_name[b]=0;
    return strstr(full,query) || strstr(short_name,query);
}

bool title_matches(const char *path,const char *query)
{
    if(!*query)return true;
    const char *leaf=strrchr(path,'/');
    leaf=leaf?leaf+1:path;
    const char *dot=strrchr(leaf,'.');
    return matches(leaf,(const unsigned char *)(dot?dot:leaf+strlen(leaf)),query);
}

bool station_matches(const char *name,const char *query)
{
    // Frequencies such as FM95.9 are part of a station name.
    return !*query || matches(name,(const unsigned char *)(name+strlen(name)),query);
}
