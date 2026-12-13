#include "transfer_files.h"
#include "esp_random.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

bool transfer_valid_path(const char *path,bool allow_root)
{
    size_t root=strlen(TRANSFER_ROOT);
    if (strncmp(path,TRANSFER_ROOT,root)) return false;
    if (!path[root]) return allow_root;
    if (path[root]!='/') return false;
    const char *component=path+root+1;
    for (const char *p=component;;p++) {
        unsigned char c=*p;
        if (!c || c=='/') {
            size_t n=p-component;
            if (!n || n>255 || component[0]==' ' || p[-1]=='.' || p[-1]==' ') return false;
            if (!c) return true;
            component=p+1;
        } else if (c<32 || c==127 || strchr("\\:*?\"<>|",c)) return false;
    }
}

// Match directory entries as returned in the listing, so alternate FAT spellings
// cannot point a destination back inside the source being copied.
static int check_entry(char *path)
{
    const char *rel=path+strlen(TRANSFER_ROOT);
    if (!strcasecmp(rel,"/.zomzz") || !strncasecmp(rel,"/.zomzz/",8)) return EACCES;
    for (char *part=(char *)rel;*part;) {
        char *end=strchr(part+1,'/');
        *part=0;
        DIR *dir=opendir(path);
        int result=dir?ENOENT:errno;
        *part='/';
        if (!dir) return result;
        if (end) *end=0;
        struct dirent *e;
        errno=0;
        while ((e=readdir(dir))) {
            if (!strcmp(part+1,e->d_name)) {result=0;break;}
            errno=0;
        }
        if (!e && errno) result=errno;
        if (end) *end='/';
        closedir(dir);
        if (result || !end) return result;
        part=end;
    }
    return 0;
}

int transfer_check_parent(char *path)
{
    if (!transfer_valid_path(path,false)) return EINVAL;
    char *last=strrchr(path,'/');
    if (last==path+strlen(TRANSFER_ROOT) && !strcasecmp(last,"/.zomzz")) return EACCES;
    *last=0;
    int result=check_entry(path);
    *last='/';
    return result;
}

static int available(char *path)
{
    int result=transfer_check_parent(path);
    if (result) return result;
    struct stat st;
    if (!stat(path,&st)) return EEXIST;
    return errno==ENOENT?0:errno;
}

int transfer_make_dir(char *path)
{
    int result=available(path);
    if (result) return result;
    return mkdir(path,0775)?errno:0;
}

static int copy_file(const char *src,const char *dst)
{
    FILE *in=fopen(src,"rb");
    if (!in) return errno;
    int fd=open(dst,O_WRONLY|O_CREAT|O_EXCL,0666);
    if (fd<0) {int err=errno;fclose(in);return err;}
    char data[2048];
    int err=0;
    size_t n;
    while ((n=fread(data,1,sizeof data,in))) {
        if (write(fd,data,n)!=(ssize_t)n) {err=errno?errno:EIO;break;}
    }
    if (ferror(in) && !err) err=EIO;
    if (close(fd) && !err) err=EIO;
    fclose(in);
    if (err) unlink(dst);
    return err;
}

typedef struct {
    char from[TRANSFER_PATH],to[TRANSFER_PATH];
    size_t consumed[TRANSFER_PATH/2];
    DIR *parents[4];
} Walk;

static int append(char *path,const char *name)
{
    size_t n=strlen(path),len=strlen(name);
    if (n+1+len>=TRANSFER_PATH) return ENAMETOOLONG;
    path[n]='/';memcpy(path+n+1,name,len+1);
    return 0;
}

// Retain shallow copy cursors. For deeper trees reopen the parent and
// skip its unchanged source entries without exhausting file handles. The destination
// directory (when copying) has already been created by the caller.
static int walk_dir(const char *src,const char *dst,bool *changed)
{
    Walk *w=calloc(1,sizeof *w);
    if (!w) return ENOMEM;
    strcpy(w->from,src);
    if (dst) strcpy(w->to,dst);
    size_t depth=0;
    DIR *dir=opendir(src);
    int err=dir?0:errno;
    while (!err) {
        errno=0;
        struct dirent *e=readdir(dir);
        if (!e) {
            err=errno;
            closedir(dir);dir=NULL;
            if (err) break;
            if (!dst) {
                if (rmdir(w->from)) {err=errno;break;}
                *changed=true;
            }
            if (!depth) break;
            *strrchr(w->from,'/')=0;
            if (dst) *strrchr(w->to,'/')=0;
            depth--;
            if (dst && depth<4) {dir=w->parents[depth];w->parents[depth]=NULL;}
            else {
                dir=opendir(w->from);
                if (!dir) {err=errno;break;}
                if (dst) for(size_t i=0;i<w->consumed[depth];i++) {
                    errno=0;
                    if (!readdir(dir)) {err=errno?errno:EIO;break;}
                }
            }
            continue;
        }
        w->consumed[depth]++;
        if (!strcmp(e->d_name,".") || !strcmp(e->d_name,"..")) continue;
        size_t a=strlen(w->from),b=strlen(w->to);
        err=append(w->from,e->d_name);
        if (!err && dst) err=append(w->to,e->d_name);
        if (err) break;
        if (e->d_type==DT_DIR) {
            if (dst && mkdir(w->to,0775)) {err=errno;break;}
            if (dst && depth<4) w->parents[depth]=dir;
            else closedir(dir);
            w->consumed[++depth]=0;
            dir=opendir(w->from);
            if (!dir) err=errno;
        } else {
            if (dst) err=copy_file(w->from,w->to);
            else if (unlink(w->from)) err=errno;
            else *changed=true;
            w->from[a]=0;w->to[b]=0;
        }
    }
    if (dir) closedir(dir);
    for (unsigned i=0;i<4;i++) if (w->parents[i]) closedir(w->parents[i]);
    free(w);
    return err;
}

int transfer_delete(char *path,bool *changed)
{
    if (!transfer_valid_path(path,false)) return EINVAL;
    int err=check_entry(path);
    if (err) return err;
    struct stat st;
    if (stat(path,&st)) return errno;
    if (S_ISDIR(st.st_mode)) return walk_dir(path,NULL,changed);
    if (unlink(path)) return errno;
    *changed=true;
    return 0;
}

int transfer_relocate(char *src,char *dst,bool copy)
{
    if (!transfer_valid_path(src,false) || !transfer_valid_path(dst,false)) return EINVAL;
    int err=check_entry(src);
    if (err) return err;
    size_t n=strlen(src);
    if (!strncmp(src,dst,n) && dst[n]=='/') return EINVAL;
    err=available(dst);
    // FatFS f_rename supports a case-only rename of the same entry.
    if (err==EEXIST && !copy && strcmp(src,dst) && !strcasecmp(src,dst)) {
        int same=check_entry(dst);
        if (same==ENOENT) err=0;
    }
    if (err) return err;
    if (!copy) return rename(src,dst)?errno:0;
    struct stat st;
    if (stat(src,&st)) return errno;
    bool folder=S_ISDIR(st.st_mode);
    // Copy into a sibling first; publish the requested name only after success.
    char temp[TRANSFER_PATH];
    int parent=(int)(strrchr(dst,'/')-dst);
    if (snprintf(temp,sizeof temp,"%.*s/Z%07lx.TMP",parent,dst,
                 (unsigned long)(esp_random()&0xfffffff))>=(int)sizeof temp) return ENAMETOOLONG;
    if (!strcasecmp(temp,dst)) return EEXIST;
    if (folder) {
        if (mkdir(temp,0775)) return errno;
        err=walk_dir(src,temp,NULL);
    } else {
        err=copy_file(src,temp);
        if (err) return err;
    }
    if (!err && rename(temp,dst)) err=errno;
    if (err) {
        bool discarded=false;
        if (folder) walk_dir(temp,NULL,&discarded);
        else unlink(temp);
    }
    return err;
}
