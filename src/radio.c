#include "radio.h"
#include "search.h"
#include <stdlib.h>
#include <limits.h>
#include "text_layout.h"
#include "swap.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

#ifndef RADIO_FILE
#define RADIO_FILE "/sd/Radio/stations.m3u"
#endif
static const struct {const char *name,*url;} presets[]={
    {"上海经典947","https://lhttp.qingting.fm/live/267/64k.mp3"},
    {"Groove Salad","https://ice5.somafm.com/groovesalad-128-mp3"},
    {"Drone Zone","https://ice5.somafm.com/dronezone-128-mp3"},
};

enum { PRESET_COUNT=sizeof presets/sizeof *presets };

// A reordered or renamed station keeps its favorite as long as its URL is unchanged.
uint64_t radio_key(const char *url)
{
    uint64_t key=UINT64_C(14695981039346656037);
    while(*url){key^=(unsigned char)*url++;key*=UINT64_C(1099511628211);}
    return key?key:1;
}
bool radio_saved(const RadioCatalog *c,uint64_t key)
{
    for(unsigned i=0;i<c->saved_count;i++)if(c->saved[i]==key)return true;
    return false;
}
static void show_row(RadioCatalog *c,unsigned i,const char *name,const char *url,uint64_t key)
{
    if(i<c->top || i-c->top>=4)return;
    unsigned row=i-c->top;
    snprintf(c->rows[row],RADIO_NAME,"%s",name);
    c->row_keys[row]=key;
    if(i==c->cursor){
        snprintf(c->selected.name,RADIO_NAME,"%s",name);
        snprintf(c->selected.url,RADIO_URL,"%s",url);
    }
}
static void index_station(RadioCatalog *c,uint32_t offset,const char *name,const char *url)
{
    uint64_t key=radio_key(url);
    if(radio_saved(c,key)!=c->saved_pass || !station_matches(name,c->query))return;
    unsigned i=c->count++;
    if(c->playing_key==key)c->playing_index=i;
    if(c->indexed)c->indexed=swap_write(SWAP_RADIO,i*sizeof offset,&offset,sizeof offset);
    show_row(c,i,name,url,key);
}
static bool next_station(FILE *f,RadioStation *item,uint32_t *offset)
{
    char line[RADIO_URL+4];
    long label=-1;
    item->name[0]=0;
    while(1){
        long pos=ftell(f);
        if(pos<0 || !fgets(line,sizeof line,f))return false;
        if(!strchr(line,'\n') && !feof(f)){
            int ch;while((ch=fgetc(f))!=EOF && ch!='\n'){}
            item->name[0]=0;label=-1;continue;
        }
        line[strcspn(line,"\r\n")]=0;
        char *p=line;
        if(!strncmp(p,"\xef\xbb\xbf",3))p+=3;
        if(!strncmp(p,"#EXTINF:",8)){
            char *comma=strchr(p,',');
            snprintf(item->name,RADIO_NAME,"%.*s",RADIO_NAME-1,comma?comma+1:"");
            label=pos;
        }else if(*p && *p!='#'){
            if((!strncmp(p,"http://",7) || !strncmp(p,"https://",8)) &&
               strlen(p)<RADIO_URL && !strpbrk(p," \t")){
                *offset=label>=0?label:pos;
                strcpy(item->url,p);
                if(!item->name[0])snprintf(item->name,RADIO_NAME,"%.*s",RADIO_NAME-1,p);
                return true;
            }
            item->name[0]=0;label=-1;
        }
    }
}
void radio_catalog_close(RadioCatalog *c)
{
    if(c->scan)fclose(c->scan);
    c->scan=NULL;
}
// Two bounded, incremental passes keep favorites first without holding a
// second station index in SRAM. With no favorites there is just one pass.
static void start_pass(RadioCatalog *c,bool saved)
{
    c->saved_pass=saved;
    if(saved && !c->saved_count)return;
    for(unsigned i=0;i<PRESET_COUNT;i++)
        index_station(c,UINT32_MAX-i,presets[i].name,presets[i].url);
    c->scan=fopen(RADIO_FILE,"rb");
}
static void finish_pass(RadioCatalog *c)
{
    radio_catalog_close(c);
    if(c->saved_pass && !c->only_saved)start_pass(c,false);
    if(!c->scan && c->cursor>=c->count && c->cursor)
        radio_catalog_move(c,c->count?c->count-1:0);
}
void radio_catalog_begin(RadioCatalog *c,unsigned cursor)
{
    radio_catalog_close(c);
    c->cursor=cursor;c->top=cursor/4*4;c->count=0;c->indexed=true;
    c->playing_index=UINT_MAX;
    c->selected.url[0]=c->selected.name[0]=0;
    start_pass(c,c->only_saved || c->saved_count);
    if(!c->scan)finish_pass(c);
}
void radio_catalog_step(RadioCatalog *c)
{
    RadioStation item;uint32_t offset;
    for(unsigned n=0;c->scan && n<12;n++){
        if(next_station(c->scan,&item,&offset))index_station(c,offset,item.name,item.url);
        else finish_pass(c);
    }
}
void radio_catalog_load(RadioCatalog *c,unsigned cursor)
{
    radio_catalog_begin(c,cursor);
    while(c->scan)radio_catalog_step(c);
}
void radio_catalog_move(RadioCatalog *c,unsigned cursor)
{
    if(!c->indexed || c->scan){radio_catalog_load(c,cursor);return;}
    if(!c->count){c->cursor=c->top=0;return;}
    if(cursor>=c->count)cursor=c->count-1;
    unsigned top=cursor/4*4;
    bool same=top==c->top && c->selected.url[0];
    c->cursor=cursor;c->top=top;
    FILE *f=NULL;bool ok=true;
    for(unsigned i=same?cursor:top;i<c->count && i<top+4;i++){
        uint32_t off;
        if(!swap_read(SWAP_RADIO,i*sizeof off,&off,sizeof off)){ok=false;break;}
        if(UINT32_MAX-off<PRESET_COUNT){
            unsigned j=UINT32_MAX-off;
            show_row(c,i,presets[j].name,presets[j].url,radio_key(presets[j].url));
        }else{
            if(!f)f=fopen(RADIO_FILE,"rb");
            RadioStation item;uint32_t pos;
            if(!f || fseek(f,off,SEEK_SET) || !next_station(f,&item,&pos) || pos!=off){ok=false;break;}
            show_row(c,i,item.name,item.url,radio_key(item.url));
        }
        if(same)break;
    }
    if(f)fclose(f);
    if(!ok)radio_catalog_load(c,cursor);
}

static void publish_title(IcyReader *r,RadioTitle callback,void *ctx)
{
    r->metadata[r->used]=0;
    char *p=strstr(r->metadata,"StreamTitle='");
    if(!p)return;
    p+=13;char *end=strstr(p,"';");if(!end)return;
    *end=0;
    for(char *s=p;s<end;){
        uint32_t cp;size_t n=text_glyph(s,end-s,&cp);
        if(!n || cp<32)return;
        s+=n;
    }
    callback(ctx,p);
}
bool icy_feed(IcyReader *r,const uint8_t *data,size_t n,RadioBytes audio,RadioTitle title,void *ctx)
{
    if(!r->interval)return audio(ctx,data,n);
    while(n){
        if(r->audio_left){
            size_t take=n<r->audio_left?n:r->audio_left;
            if(!audio(ctx,data,take))return false;
            r->audio_left-=take;data+=take;n-=take;
        }else if(r->metadata_left){
            size_t take=n<r->metadata_left?n:r->metadata_left;
            size_t room=sizeof r->metadata-1-r->used,keep=take<room?take:room;
            memcpy(r->metadata+r->used,data,keep);r->used+=keep;
            r->metadata_left-=take;data+=take;n-=take;
            if(!r->metadata_left){publish_title(r,title,ctx);r->audio_left=r->interval;}
        }else{
            r->metadata_left=16u*(*data++);n--;r->used=0;
            if(!r->metadata_left)r->audio_left=r->interval;
        }
    }
    return true;
}
