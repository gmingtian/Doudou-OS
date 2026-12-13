#include "catalog.h"
#include "swap.h"
#include <strings.h>
#include <string.h>

typedef struct {uint32_t pos,order,match;} Entry;
static uint32_t tracks,names_end;
static bool put(uint32_t i,unsigned field,uint32_t value)
{
    return swap_write(SWAP_INDEX,i*sizeof(Entry)+field,&value,sizeof value);
}
static bool get(uint32_t i,unsigned field,uint32_t *value)
{
    return swap_read(SWAP_INDEX,i*sizeof(Entry)+field,value,sizeof *value);
}
void catalog_reset(void) {tracks=0;names_end=0;}
bool catalog_add(const char *path)
{
    size_t n=strlen(path)+1;
    if (tracks>=UINT32_MAX/sizeof(Entry) || n>512 || names_end>UINT32_MAX-2-n) return false;
    uint16_t len=n;
    Entry entry={names_end,tracks,0};
    if (!swap_write(SWAP_NAMES,names_end,&len,2) || !swap_write(SWAP_NAMES,names_end+2,path,n) ||
        !swap_write(SWAP_INDEX,tracks*sizeof entry,&entry,sizeof entry)) return false;
    names_end+=2+n;tracks++;return true;
}
size_t catalog_count(void){return tracks;}
static bool name_by_id(uint32_t id,char *out,size_t cap)
{
    uint32_t pos;uint16_t len;
    if (id>=tracks || !cap || !get(id,offsetof(Entry,pos),&pos) ||
        !swap_read(SWAP_NAMES,pos,&len,2) || !len || len>512) return false;
    size_t n=len<cap?len:cap;
    if (!swap_read(SWAP_NAMES,pos+2,out,n)) return false;
    out[n-1]=0;return true;
}
bool catalog_name(size_t sorted,char *out,size_t cap)
{
    uint32_t id;
    return sorted<tracks && get(sorted,offsetof(Entry,order),&id) && name_by_id(id,out,cap);
}
bool catalog_match_set(size_t row,size_t sorted)
{
    return row<tracks && sorted<tracks && put(row,offsetof(Entry,match),sorted);
}

bool catalog_find(const char *path,size_t *index)
{
    size_t lo=0,hi=tracks;
    char name[512];
    while (lo<hi) {
        size_t mid=lo+(hi-lo)/2;
        if (!catalog_name(mid,name,sizeof name)) return false;
        int cmp=strcasecmp(name,path);
        if (!cmp) {*index=mid;return true;}
        if (cmp<0) lo=mid+1;
        else hi=mid;
    }
    return false;
}
bool catalog_match_get(size_t row,size_t *sorted)
{
    uint32_t id;
    if (row>=tracks || !get(row,offsetof(Entry,match),&id) || id>=tracks) return false;
    *sorted=id;return true;
}
bool catalog_sort(void)
{
    unsigned src=offsetof(Entry,order),dst=offsetof(Entry,match);
    for (uint32_t width=1;width<tracks;width*=2) {
        for (uint32_t lo=0;lo<tracks;lo+=2*width) {
            uint32_t mid=lo+width<tracks?lo+width:tracks,hi=mid+width<tracks?mid+width:tracks;
            uint32_t a=lo,b=mid,left=0,right=0;
            bool have_left=false,have_right=false;
            char lname[512],rname[512];
            for (uint32_t out=lo;out<hi;out++) {
                if (a<mid && !have_left) {
                    if (!get(a,src,&left) || !name_by_id(left,lname,sizeof lname)) return false;
                    have_left=true;
                }
                if (b<hi && !have_right) {
                    if (!get(b,src,&right) || !name_by_id(right,rname,sizeof rname)) return false;
                    have_right=true;
                }
                bool take_left=have_left && (!have_right || strcasecmp(lname,rname)<=0);
                if (!put(out,dst,take_left?left:right)) return false;
                if (take_left) {a++;have_left=false;} else {b++;have_right=false;}
            }
        }
        unsigned t=src;src=dst;dst=t;
    }
    if (src!=offsetof(Entry,order)) for(uint32_t i=0;i<tracks;i++){
        uint32_t id;if (!get(i,src,&id) || !put(i,offsetof(Entry,order),id)) return false;
    }
    return true;
}
