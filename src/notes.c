#include "notes.h"
#include "text_layout.h"
#include "locale_ui.h"
#include "transfer_files.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define NOTES_ROOT "/sd/Notes"
#define RECOVERY NOTES_ROOT "/.doudou-save"
#define STAGED RECOVERY "/new"
#define BACKUP RECOVERY "/old"
#define TARGET RECOVERY "/target"
enum { NOTE_LIMIT=16384, CANDIDATES=4 };
static const struct { const char *key,*letters; } pinyin[]={
#include "pinyin.inc"
};
typedef struct {
    char path[512],composition[9];
    char *text;
    size_t size,cap,cursor;
    unsigned group;
    bool chinese,dirty,existing,bom,name_only,select_all;
    const char *message;
} Note;
static Note *note;

static const char *candidates(void)
{
    size_t lo=0,hi=sizeof pinyin/sizeof pinyin[0];
    while(lo<hi){
        size_t mid=lo+(hi-lo)/2;
        int cmp=strcmp(note->composition,pinyin[mid].key);
        if(!cmp)return pinyin[mid].letters;
        if(cmp<0)hi=mid;else lo=mid+1;
    }
    return "";
}
static bool reserve(size_t len)
{
    if(note->name_only && len>255){
        note->message=note->path[0]?"文件名过长":"歌单名过长";return false;
    }
    if(len>NOTE_LIMIT-(note->bom?3:0)){note->message="笔记已满";return false;}
    if(len+1<=note->cap)return true;
    size_t cap=note->cap?note->cap:256;
    while(cap<len+1)cap=cap>NOTE_LIMIT/2?NOTE_LIMIT+1:2*cap;
    char *next=realloc(note->text,cap);
    if(!next){note->message="内存不足";return false;}
    note->text=next;note->cap=cap;return true;
}
static void close_note(void)
{
    if(note){free(note->text);free(note);note=NULL;}
}
const char *input_name_open(bool english)
{
    if(note)return "笔记已打开";
    note=calloc(1,sizeof *note);
    if(!note)return "内存不足";
    note->chinese=!english;note->name_only=true;
    if(!reserve(0)){close_note();return "内存不足";}
    note->text[0]=0;return NULL;
}
const char *input_name_prefill(const char *name,size_t bytes)
{
    if(!note || !note->name_only)return "歌单名无效";
    if(!reserve(bytes))return note->message;
    memcpy(note->text,name,bytes);note->text[bytes]=0;
    note->size=note->cursor=bytes;note->select_all=true;
    return NULL;
}
const char *input_name_text(void){return note && note->name_only?note->text:"";}
bool input_name_composing(void){return note && note->composition[0];}
void input_name_close(void){if(note && note->name_only)close_note();}
static bool root_file(const char *p)
{
    const size_t n=sizeof(NOTES_ROOT);
    return !strncmp(p,NOTES_ROOT "/",n) && p[n] && !strchr(p+n,'/') && p[n]!='.' &&
           strlen(p)>4 && !strcasecmp(p+strlen(p)-4,".txt");
}
const char *note_rename_begin(const char *path,bool english)
{
    if(!root_file(path) || strlen(path)>=sizeof note->path)return "文件路径过长";
    const char *err=input_name_open(english);
    if(err)return err;
    strcpy(note->path,path);
    const char *leaf=strrchr(path,'/')+1;
    size_t stem=strlen(leaf)-4;
    if(!reserve(stem)){const char *why=note->message;close_note();return why;}
    memcpy(note->text,leaf,stem);note->text[stem]=0;
    note->size=note->cursor=stem;note->select_all=true;
    return NULL;
}
const char *note_rename_commit(char *leaf,size_t cap)
{
    if(!note || !note->name_only || !note->path[0])return "笔记读取失败";
    const char *name=note->text;
    size_t stem=note->size;
    if(stem>=4 && !strcasecmp(name+stem-4,".txt"))stem-=4;
    if(!stem || stem+4>=cap || name[0]=='.' || strchr(name,'/') ||
       name[stem-1]==' ' || name[stem-1]=='.')return "文件名无效";
    snprintf(leaf,cap,"%.*s%s",(int)stem,name,strrchr(note->path,'.'));
    char dest[512];
    if(snprintf(dest,sizeof dest,NOTES_ROOT "/%s",leaf)>=(int)sizeof dest ||
       !transfer_valid_path(dest,false))return "文件名无效";
    if(strcmp(note->path,dest)){
        int err=transfer_relocate(note->path,dest,false);
        if(err)return err==EEXIST?"文件名已存在":"重命名失败";
    }
    close_note();return NULL;
}
static void clean_journal(void)
{
    unlink(STAGED);unlink(BACKUP);unlink(TARGET);rmdir(RECOVERY);
}
// The journal is created exclusively before every edit commit. The original
// remains at its name or in 'old' until the new file is fully synced.
void notes_recover(void)
{
    char path[512];FILE *f=fopen(TARGET,"rb");
    if(!f){
        struct stat st;
        if(errno==ENOENT && stat(BACKUP,&st) && errno==ENOENT) rmdir(RECOVERY);
        return;
    }
    size_t n=fread(path,1,sizeof path,f);fclose(f);
    bool valid=n && n<sizeof path;
    if(valid){path[n]=0;valid=root_file(path);}
    if(!valid){
        struct stat old;
        if(stat(BACKUP,&old) && errno==ENOENT) clean_journal();
        return;
    }
    struct stat st;
    if(stat(path,&st)) {
        if(errno!=ENOENT)return;
        if(rename(BACKUP,path) && errno!=ENOENT)return;
    }
    clean_journal();
}
const char *note_open(const char *path,bool english)
{
    if(note)return "笔记已打开";
    if(mkdir(NOTES_ROOT,0775) && errno!=EEXIST)return "存储卡写入失败";
    notes_recover();
    note=calloc(1,sizeof *note);
    if(!note)return "内存不足";
    note->chinese=!english;
    const char *err=NULL;
    if(!path){
        for(unsigned i=1;i<=99999;i++){
            snprintf(note->path,sizeof note->path,NOTES_ROOT "/NOTE%05u.txt",i);
            struct stat st;
            if(stat(note->path,&st)){if(errno!=ENOENT)err="目录读取失败";break;}
            if(i==99999)err="无法创建笔记";
        }
        if(!err && !reserve(0))err=note->message;
        if(!err)note->text[0]=0;
    } else {
        if(!root_file(path) || strlen(path)>=sizeof note->path)err="文件路径过长";
        struct stat st;
        if(!err && (stat(path,&st) || !S_ISREG(st.st_mode)))err="笔记读取失败";
        if(!err && st.st_size>NOTE_LIMIT)err="笔记超过 16 KiB";
        if(!err && !reserve(st.st_size))err=note->message;
        if(!err){
            strcpy(note->path,path);
            FILE *f=fopen(path,"rb");
            note->size=st.st_size;
            if(!f || fread(note->text,1,note->size,f)!=note->size)err="笔记读取失败";
            if(f)fclose(f);
        }
        if(!err){
            if(note->size>=3 && !memcmp(note->text,"\xef\xbb\xbf",3)){
                note->bom=true;note->size-=3;memmove(note->text,note->text+3,note->size);
            }
            for(size_t i=0;i<note->size;){
                uint32_t cp;size_t n=text_glyph(note->text+i,note->size-i,&cp);
                if(!n || !cp){err="需要 UTF-8 文本";break;}i+=n;
            }
            note->text[note->size]=0;note->cursor=note->size;note->existing=true;
        }
    }
    if(err)close_note();
    return err;
}
static bool write_file(const char *path,const char *data,size_t n,bool bom)
{
    int fd=open(path,O_CREAT|O_EXCL|O_WRONLY,0664);
    if(fd<0)return false;
    bool ok=(!bom || write(fd,"\xef\xbb\xbf",3)==3) && write(fd,data,n)==(ssize_t)n && fsync(fd)==0;
    if(close(fd))ok=false;
    if(!ok)unlink(path);
    return ok;
}
const char *note_save_close(void)
{
    if(!note)return NULL;
    if(note->composition[0]){note->composition[0]=0;note->message="拼音已取消";return note->message;}
    if(!note->dirty){close_note();return NULL;}
    bool ok;
    if(!note->existing){
        ok=write_file(note->path,note->text,note->size,false);
    }else{
        notes_recover();
        if(mkdir(RECOVERY,0775)){note->message="无法创建保存备份";return note->message;}
        ok=write_file(TARGET,note->path,strlen(note->path),false) && write_file(STAGED,note->text,note->size,note->bom);
        if(ok)ok=rename(note->path,BACKUP)==0;
        if(ok && rename(STAGED,note->path)){
            ok=false;
            if(rename(BACKUP,note->path)){note->message="已保留恢复备份";return note->message;}
        }
        clean_journal();
    }
    if(!ok){note->message="保存失败，请重试";return note->message;}
    close_note();return NULL;
}
static bool insert(const char *s,size_t n)
{
    if(!reserve((note->select_all?0:note->size)+n))return false;
    if(note->select_all){note->select_all=false;note->size=note->cursor=0;note->text[0]=0;}
    memmove(note->text+note->cursor+n,note->text+note->cursor,note->size-note->cursor+1);
    memcpy(note->text+note->cursor,s,n);note->cursor+=n;note->size+=n;note->dirty=true;return true;
}
static size_t previous(void)
{
    size_t pos=note->cursor;if(!pos)return 0;
    do{--pos;}while(pos && ((unsigned char)note->text[pos]&0xc0)==0x80);
    if(pos && note->text[pos]=='\n' && note->text[pos-1]=='\r')--pos;
    return pos;
}
void note_key(char k)
{
    if(!note)return;
    note->message=NULL;
    size_t n=strlen(note->composition);
    if(k=='\t'){note->chinese=!note->chinese;note->composition[0]=0;return;}
    if(note->chinese && ((k>='a'&&k<='z')||(k>='A'&&k<='Z'))){
        if(n+1<sizeof note->composition){note->composition[n]=k|32;note->composition[n+1]=0;note->group=0;}
        return;
    }
    if(n){
        if(k=='\b'){note->composition[n-1]=0;note->group=0;return;}
        const char *letters=candidates();size_t count=strlen(letters)/3;
        if(k==']' || k=='['){
            unsigned pages=(count+CANDIDATES-1)/CANDIDATES;
            if(pages)note->group=(note->group+(k==']'?1:pages-1))%pages;
        }else if(k==' ' || k=='\n' || (k>='1'&&k<='4')){
            unsigned i=note->group*CANDIDATES+(k>='1'&&k<='4'?k-'1':0);
            if(i<count && insert(letters+3*i,3))note->composition[0]=0;
        }
        return;
    }
    if(note->select_all && (k==KEY_NOTE_LEFT || k==KEY_NOTE_RIGHT || k=='\b')){
        note->select_all=false;
        note->cursor=k==KEY_NOTE_RIGHT?note->size:0;
        if(k=='\b'){note->size=0;note->text[0]=0;}
        return;
    }
    if(k==KEY_NOTE_LEFT){note->cursor=previous();return;}
    if(k==KEY_NOTE_RIGHT && note->cursor<note->size){
        uint32_t cp;size_t step=text_glyph(note->text+note->cursor,note->size-note->cursor,&cp);
        if(cp=='\r' && note->cursor+step<note->size && note->text[note->cursor+step]=='\n')++step;
        note->cursor+=step;return;
    }
    if(k=='\b' && note->cursor){
        size_t start=previous();
        memmove(note->text+start,note->text+note->cursor,note->size-note->cursor+1);
        note->size-=note->cursor-start;note->cursor=start;note->dirty=true;
    }else if(k=='\n' || (k>=32 && k<=126))insert(&k,1);
}
void note_view(PlayerView *v)
{
    if(!note)return;
    size_t starts[4]={0},pos=0;unsigned lines=0,where=0;
    for(;;){
        starts[lines++%4]=pos;
        size_t span=text_line(note->text+pos,note->size-pos,NULL,NULL);
        bool ends=span && (note->text[pos+span-1]=='\r'||note->text[pos+span-1]=='\n');
        if(note->cursor<pos+span || !span || (note->cursor==note->size && note->cursor==pos+span && !ends)){
            text_line(note->text+pos,note->cursor-pos,NULL,&where);break;
        }
        pos+=span;
    }
    unsigned first=lines>4?lines-4:0;
    v->name_selected=note->select_all;v->row_selected=lines-1-first;v->progress=where;
    pos=starts[first%4];
    for(unsigned i=0;i<4;i++)pos+=text_line(note->text+pos,note->size-pos,v->rows[i],NULL);
    if (!note->name_only)
        snprintf(v->filename,sizeof v->filename,"%s",strrchr(note->path,'/')+1);
    snprintf(v->query,sizeof v->query,"%s",note->composition);
    v->menu=note->chinese;v->hint=ui_tr(note->message);
    const char *letters=candidates();size_t count=strlen(letters)/3,used=0;
    for(unsigned i=0;i<CANDIDATES && note->group*CANDIDATES+i<count;i++)
        used+=snprintf(v->location+used,sizeof v->location-used,"%u%.3s ",i+1,letters+3*(note->group*CANDIDATES+i));
    v->row_total=(count+3)/4;v->row_count=note->group+1;
}
