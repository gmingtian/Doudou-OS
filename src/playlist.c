#include "playlist.h"
#include "catalog.h"
#include "swap.h"
#include "transfer_files.h"
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static FILE *input;
static const char *const io_error="歌单读写失败";
bool list_valid_path(const char *path)
{
    if (!path || strncmp(path,PLAYLIST_ROOT "/",sizeof PLAYLIST_ROOT)) return false;
    const char *leaf=path+sizeof PLAYLIST_ROOT;
    const char *ext=strrchr(leaf,'.');
    return *leaf && *leaf!='.' && !strchr(leaf,'/') && ext && !strcasecmp(ext,".m3u8") && strlen(path)<PLAYLIST_PATH;
}
static const char *named_path(const char *name,char *out,size_t cap)
{
    size_t len=strlen(name);
    if(len>=5 && !strcasecmp(name+len-5,".m3u8"))len-=5;
    if (!len || len>250 || name[0]=='.' || name[0]==' ' || name[len-1]=='.' || name[len-1]==' ' ||
        strpbrk(name,"/\\:*?\"<>|") || strspn(name," ")==len) return "歌单名无效";
    for (const unsigned char *p=(const unsigned char*)name;*p;p++) if (*p<32) return "歌单名无效";
    if (snprintf(out,cap,PLAYLIST_ROOT "/%.*s.m3u8",(int)len,name)>=(int)cap) return "歌单名无效";
    return transfer_valid_path(out,false)?NULL:"歌单名无效";
}
const char *list_rename(char *path,const char *name,char *out,size_t cap)
{
    const char *err=named_path(name,out,cap);
    if(err || !list_valid_path(path))return err?err:io_error;
    if(!strcmp(path,out))return NULL;
    int code=transfer_relocate(path,out,false);
    return !code?NULL:code==EEXIST?"歌单名称已存在":io_error;
}
const char *list_create(const char *name,char *out,size_t cap)
{
    const char *err=named_path(name,out,cap);
    if(err)return err;
    if (mkdir(PLAYLIST_ROOT,0775) && errno!=EEXIST) return io_error;
    int fd=open(out,O_WRONLY|O_CREAT|O_EXCL,0664);
    if (fd<0) return errno==EEXIST?"歌单名称已存在":io_error;
    bool ok=write(fd,"#EXTM3U\n",8)==8 && !fsync(fd);
    if (close(fd)) ok=false;
    if (!ok) unlink(out);
    return ok?NULL:io_error;
}
// All reads use the same parser. Overlong lines and moved tracks are skipped.
static char *track_line(FILE *f,char *buf,size_t cap)
{
    if (!fgets(buf,cap,f)) return NULL;
    if (!strchr(buf,'\n') && !feof(f)) {
        int c;while ((c=fgetc(f))!=EOF && c!='\n') {}
        return buf+strlen(buf);
    }
    buf[strcspn(buf,"\r\n")]=0;
    char *p=buf;
    if (!strncmp(p,"\xef\xbb\xbf",3)) p+=3;
    if (!strncmp(p,"../Music/",9)) return p+9;
    if (!strncmp(p,"/Music/",7)) return p+7;
    return p+strlen(p);
}
void list_cancel(void) {if(input){fclose(input);input=NULL;}}
bool list_scanning(void) {return input!=NULL;}
const char *list_begin(SongList *list,const char *path,unsigned region)
{
    list_cancel();
    if (!list_valid_path(path) || !(input=fopen(path,"rb"))) return io_error;
    list->count=0;list->region=region;strcpy(list->path,path);return NULL;
}
const char *list_scan_step(SongList *list)
{
    char line[544];
    if (!input) return NULL;
    char *p=track_line(input,line,sizeof line);
    if (!p) {
        bool ok=!ferror(input);list_cancel();return ok?NULL:io_error;
    }
    size_t id;
    if (*p && catalog_find(p,&id)) {
        uint32_t value=id;
        if (list->count>=UINT32_MAX/4 || !swap_write(list->region,list->count*4,&value,4)){
            list_cancel();return io_error;
        }
        ++list->count;
    }
    return NULL;
}
bool list_track(const SongList *list,size_t pos,size_t *song)
{
    uint32_t id;
    if (pos>=list->count || !swap_read(list->region,pos*4,&id,4) || id>=catalog_count()) return false;
    *song=id;return true;
}
#define EDIT_DIR PLAYLIST_ROOT "/.doudou-edit"
#define EDIT_TARGET EDIT_DIR "/target"
#define EDIT_OLD EDIT_DIR "/old"
#define EDIT_NEW EDIT_DIR "/new"

static bool clear_edit(void)
{
    const char *files[]={EDIT_NEW,EDIT_OLD,EDIT_TARGET};
    for(unsigned i=0;i<3;i++)if(unlink(files[i]) && errno!=ENOENT)return false;
    return !rmdir(EDIT_DIR) || errno==ENOENT;
}
bool list_recover(void)
{
    struct stat st;
    if(stat(EDIT_DIR,&st))return errno==ENOENT;
    // Only move or discard the backup once its original filename is known.
    if(stat(EDIT_OLD,&st))return errno==ENOENT && clear_edit();
    char path[PLAYLIST_PATH];
    FILE *f=fopen(EDIT_TARGET,"rb");
    if(!f)return false;
    size_t n=fread(path,1,sizeof path,f);
    bool valid=!ferror(f) && n && n<sizeof path;
    fclose(f);
    if(!valid)return false;
    path[n]=0;
    if(!list_valid_path(path))return false;
    if(stat(path,&st) && (errno!=ENOENT || rename(EDIT_OLD,path)))return false;
    return clear_edit();
}
static bool copy_range(FILE *src,FILE *dst,long from,long to)
{
    unsigned char buffer[1024];
    if(from<0 || to<from || fseek(src,from,SEEK_SET))return false;
    while(from<to){
        size_t n=(size_t)(to-from)>sizeof buffer?sizeof buffer:(size_t)(to-from);
        if(fread(buffer,1,n,src)!=n || fwrite(buffer,1,n,dst)!=n)return false;
        from+=(long)n;
    }
    return true;
}
typedef struct {
    uint8_t *pending;
    size_t first,count,changed,row,expected;
} Edit;
static bool stage_changes(FILE *src,FILE *dst,Edit *edit)
{
    char line[544];
    size_t row=0;
    long previous_info=-1,cut_start=-1,cut_end=-1;
    for(;;){
        long start=ftell(src);
        if(start<0)return false;
        char *name=track_line(src,line,sizeof line);
        if(!name)break;
        size_t id;
        if(*name && catalog_find(name,&id)){
            if(edit->pending){
                if(id>=edit->first && id-edit->first<edit->count){
                    size_t bit=id-edit->first;
                    edit->pending[bit/8]&=~(1u<<(bit%8));
                }
            }else if(row==edit->row){
                if(id!=edit->expected)return false;
                cut_start=previous_info<0?start:previous_info;
                cut_end=ftell(src);
                break;
            }
            row++;
        }
        previous_info=!strncmp(line,"#EXTINF:",8)?start:-1;
    }
    if(ferror(src) || fseek(src,0,SEEK_END))return false;
    long end=ftell(src);
    if(end<0)return false;
    if(!edit->pending){
        if(cut_start<0 || cut_end<0)return false;
        edit->changed=1;
        return copy_range(src,dst,0,cut_start) && copy_range(src,dst,cut_end,end);
    }
    for(size_t i=0;i<edit->count;i++)if(edit->pending[i/8]&(1u<<(i%8))){
        if(!edit->changed){
            if(!copy_range(src,dst,0,end))return false;
            if(end){
                if(fseek(src,-1,SEEK_END))return false;
                int last=fgetc(src);
                if(last==EOF || (last!='\n' && fputc('\n',dst)==EOF))return false;
            }
        }
        if(!catalog_name(edit->first+i,line,sizeof line) || fprintf(dst,"../Music/%s\n",line)<0)return false;
        edit->changed++;
    }
    return true;
}
static const char *edit_file(const char *path,Edit *edit)
{
    if(!list_valid_path(path) || !list_recover() || mkdir(EDIT_DIR,0775))return io_error;
    FILE *target=fopen(EDIT_TARGET,"wb");
    bool ok=target && fputs(path,target)>=0 && !fflush(target) && !fsync(fileno(target));
    if(target && fclose(target))ok=false;
    FILE *src=ok?fopen(path,"rb"):NULL;
    FILE *dst=src?fopen(EDIT_NEW,"wb"):NULL;
    ok=src && dst && stage_changes(src,dst,edit) && !fflush(dst) && !fsync(fileno(dst));
    if(dst && fclose(dst))ok=false;
    if(src)fclose(src);
    if(ok && edit->changed)ok=!rename(path,EDIT_OLD) && !rename(EDIT_NEW,path);
    bool recovered=list_recover();
    return ok && recovered?NULL:io_error;
}
const char *list_append(const char *path,size_t song)
{
    uint8_t bit=1;
    Edit edit={.first=song,.count=1,.pending=&bit};
    const char *err=edit_file(path,&edit);
    if(err)return err;
    return edit.changed?NULL:"歌曲已在歌单中";
}
const char *list_add_selected(const char *path,const uint8_t *selection,size_t count,size_t *added)
{
    *added=0;
    if(!selection || !count)return "请选择歌曲";
    size_t bytes=(count+7)/8;
    Edit edit={.count=count,.pending=malloc(bytes)};
    if(!edit.pending)return "内存不足";
    memcpy(edit.pending,selection,bytes);
    const char *err=edit_file(path,&edit);
    free(edit.pending);
    if(!err)*added=edit.changed;
    return err;
}
const char *list_remove(const SongList *list,size_t pos)
{
    Edit edit={.row=pos};
    if(!list_track(list,pos,&edit.expected))return io_error;
    return edit_file(list->path,&edit);
}

static uint32_t permute(uint32_t pos,uint32_t count,uint32_t seed)
{
    if (count<=1) return 0;
    unsigned bits=32-__builtin_clz(count-1);
    uint32_t mask=UINT32_MAX>>(32-bits);
    unsigned shift=(bits+1)/2;
    do {
        pos=(pos+seed)&mask;
        pos^=pos>>shift;
        pos=(pos*((seed>>8)|5u))&mask;
        pos^=pos>>shift;
        pos=(pos*0x9e3779b1u+(seed>>16))&mask;
    } while (pos>=count);
    return pos;
}
void shuffle_start(Shuffle *s,uint32_t count,uint32_t current,uint32_t seed)
{
    s->seed=seed;s->rank=0;s->shift=count?(current+count-permute(0,count,seed))%count:0;
}
uint32_t shuffle_step(Shuffle *s,uint32_t count,int direction)
{
    if (!count) return 0;
    s->rank=(s->rank+(direction>0?1:count-1))%count;
    return (permute(s->rank,count,s->seed)+s->shift)%count;
}
