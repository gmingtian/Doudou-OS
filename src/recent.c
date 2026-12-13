#include "recent.h"
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>

#ifndef RECENT_ROOT
#define RECENT_ROOT "/sd/.zomzz"
#endif
static const char *const paths[]={RECENT_ROOT "/MUSIC.HST",RECENT_ROOT "/RADIO.HST"};
enum { SLOTS=RECENT_LIMIT+1 };
typedef struct {uint32_t seq;RecentItem item;uint32_t checksum;} Record;
typedef struct {
    uint64_t keys[RECENT_LIMIT];
    uint8_t slots[RECENT_LIMIT],count;
    uint32_t newest;
    bool writable;
} History;
static History history[2];

static uint64_t hash(const void *data,size_t n)
{
    uint64_t h=UINT64_C(14695981039346656037);
    const unsigned char *p=data;
    while(n--){h^=*p++;h*=UINT64_C(1099511628211);}
    return h;
}
static uint32_t checksum(const Record *r)
{
    return (uint32_t)hash(r,sizeof *r-sizeof r->checksum);
}
static bool valid(const Record *r,bool radio)
{
    const RecentItem *item=&r->item;
    if(!r->seq || checksum(r)!=r->checksum || !item->source[0] ||
       !memchr(item->source,0,sizeof item->source) || !memchr(item->name,0,sizeof item->name))return false;
    return !radio || (strlen(item->source)<384 && !strpbrk(item->source," \t\r\n") &&
        (!strncmp(item->source,"https://",8) || !strncmp(item->source,"http://",7)));
}
static void push(History *h,uint64_t key,unsigned slot,uint32_t seq)
{
    unsigned i=0;
    while(i<h->count && h->keys[i]!=key)i++;
    if(i==RECENT_LIMIT)i--;
    else if(i==h->count)h->count++;
    memmove(h->keys+1,h->keys,i*sizeof h->keys[0]);
    memmove(h->slots+1,h->slots,i);
    h->keys[0]=key;h->slots[0]=slot;h->newest=seq;
}
void recent_init(void)
{
    memset(history,0,sizeof history);
    for(unsigned kind=0;kind<2;kind++){
        History *h=&history[kind];
        FILE *f=fopen(paths[kind],"rb");
        if(!f){h->writable=errno==ENOENT;continue;}
        char magic[8];
        if(fread(magic,1,8,f)!=8 || memcmp(magic,"DDHIST01",8)){fclose(f);continue;}
        uint32_t seq[SLOTS]={0};
        uint64_t keys[SLOTS];
        Record r;
        for(unsigned i=0;i<SLOTS && fread(&r,1,sizeof r,f)==sizeof r;i++){
            if(!valid(&r,kind))continue;
            seq[i]=r.seq;keys[i]=hash(r.item.source,strlen(r.item.source));
        }
        h->writable=!ferror(f);
        fclose(f);
        for(;;){
            unsigned first=SLOTS;
            for(unsigned i=0;i<SLOTS;i++)
                if(seq[i] && (first==SLOTS || seq[i]<seq[first]))first=i;
            if(first==SLOTS)break;
            push(h,keys[first],first,seq[first]);seq[first]=0;
        }
    }
}
unsigned recent_count(bool radio){return history[radio].count;}
bool recent_get(bool radio,unsigned index,RecentItem *out)
{
    History *h=&history[radio];
    if(index>=h->count)return false;
    FILE *f=fopen(paths[radio],"rb");
    if(!f)return false;
    Record r;
    bool ok=!fseek(f,8+h->slots[index]*sizeof r,SEEK_SET) && fread(&r,1,sizeof r,f)==sizeof r
        && valid(&r,radio) && hash(r.item.source,strlen(r.item.source))==h->keys[index];
    fclose(f);
    if(ok)*out=r.item;
    return ok;
}
bool recent_add(bool radio,const char *source,const char *name)
{
    History *h=&history[radio];
    if(!h->writable || !source || !*source || strlen(source)>=sizeof(((RecentItem*)0)->source))return false;
    uint64_t key=hash(source,strlen(source));
    if(h->count && h->keys[0]==key)return true;
    // Write to the spare slot before changing the in-memory order. A torn
    // record fails its checksum and the last 20 entries survive a reset.
    uint32_t occupied=0;
    for(unsigned i=0;i<h->count;i++)occupied|=1u<<h->slots[i];
    unsigned slot=0;while(occupied&(1u<<slot))slot++;
    Record r={.seq=h->newest+1};
    strcpy(r.item.source,source);
    if(name)snprintf(r.item.name,sizeof r.item.name,"%s",name);
    r.checksum=checksum(&r);
    if(!valid(&r,radio))return false;
    FILE *f=fopen(paths[radio],"r+b");
    if(!f){
        if(errno!=ENOENT)return false;
        mkdir(RECENT_ROOT,0775);
        int fd=open(paths[radio],O_RDWR|O_CREAT|O_EXCL,0600);
        if(fd<0)return false;
        f=fdopen(fd,"w+b");
        if(!f){close(fd);return false;}
        if(fwrite("DDHIST01",1,8,f)!=8){fclose(f);return false;}
    }
    bool ok=!fseek(f,8+slot*sizeof r,SEEK_SET) && fwrite(&r,1,sizeof r,f)==sizeof r;
    if(fclose(f) || !ok)return false;
    push(h,key,slot,r.seq);
    return true;
}
