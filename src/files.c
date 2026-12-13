#include "files.h"
#include "playlist.h"
#include "transfer_files.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <errno.h>
#include <stdlib.h>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static FileBrowser browser;
static unsigned filter;
static const char *root(void) {return filter==FILES_PLAYLISTS?PLAYLIST_ROOT:filter==FILES_NOTES?"/sd/Notes":filter==FILES_RECORDINGS?"/sd/Recordings":filter==FILES_BOOKS?"/sd/Books":filter==FILES_REMOTES?"/sd/Remotes":"/sd";}
static int read_rows(const char *focus)
{
    browser.total=0;
    browser.top=browser.cursor>2?browser.cursor-2:0;
    DIR *dir=opendir(browser.path);
    browser.accessible=dir!=NULL;
    if (!dir) return -1;
    int found=-1;
    struct dirent *e;
    while ((e=readdir(dir))) {
        if (!strcmp(e->d_name,".") || !strcmp(e->d_name,"..")) continue;
        if ((filter==FILES_NOTES || filter==FILES_PLAYLISTS) && (e->d_type==DT_DIR || e->d_name[0]=='.')) continue;
        if (filter!=FILES_ALL && e->d_type!=DT_DIR) {
            const char *ext=strrchr(e->d_name,'.');
            if (!ext || strcasecmp(ext,filter==FILES_PLAYLISTS?".m3u8":filter==FILES_RECORDINGS?".wav":(filter==FILES_BOOKS || filter==FILES_NOTES)?".txt":filter==FILES_REMOTES?".ir":".bin")) continue;
        }
        unsigned i=browser.total++;
        if(focus && !strcmp(e->d_name,focus))found=i;
        if (i<browser.top || i>=browser.top+4) continue;
        FileEntry *row=&browser.rows[i-browser.top];
        snprintf(row->name,sizeof row->name,"%s",e->d_name);
        char path[800];
        snprintf(path,sizeof path,"%s/%s",browser.path,e->d_name);
        struct stat st={0};
        stat(path,&st);
        row->folder=e->d_type==DT_DIR || S_ISDIR(st.st_mode);
        row->bytes=st.st_size;
    }
    closedir(dir);
    return found;
}
static void load(void){read_rows(NULL);}
void files_focus(const char *leaf)
{
    int row=read_rows(leaf);
    if(row>=0 && browser.cursor!=(unsigned)row){browser.cursor=row;load();}
}
void files_refresh(void)
{
    load();
    if (browser.cursor && browser.cursor>=browser.total) {
        browser.cursor=browser.total?browser.total-1:0;
        load();
    }
}

enum { ERASE_IDLE, ERASE_BUSY, ERASE_DONE };
static atomic_int erase_state;
static int erase_error;
static bool erase_changed;
static void erase_worker(void *arg)
{
    char *path=arg;
    bool changed=false;
    erase_error=transfer_delete(path,&changed);
    free(path);
    erase_changed=changed;
    atomic_store(&erase_state,ERASE_DONE);
    vTaskDelete(NULL);
}
int files_delete_start(const char *path)
{
    if (atomic_load(&erase_state)!=ERASE_IDLE) return EBUSY;
    if (!transfer_valid_path(path,false)) return EINVAL;
    char *copy=strdup(path);
    if (!copy) return ENOMEM;
    atomic_store(&erase_state,ERASE_BUSY);
    if (xTaskCreate(erase_worker,"file_delete",4096,copy,2,NULL)==pdPASS) return 0;
    free(copy);atomic_store(&erase_state,ERASE_IDLE);return ENOMEM;
}
bool files_delete_result(int *error,bool *changed)
{
    if (atomic_load(&erase_state)!=ERASE_DONE) return false;
    *error=erase_error;*changed=erase_changed;
    atomic_store(&erase_state,ERASE_IDLE);return true;
}

void files_open_root(unsigned mode) {filter=mode;strcpy(browser.path,root());browser.cursor=0;load();}
void files_move(int direction)
{
    if (!browser.total) return;
    browser.cursor=(browser.cursor+(direction>0?1:browser.total-1))%browser.total;
    load();
}
bool files_parent(void)
{
    if (!strcmp(browser.path,root())) return false;
    *strrchr(browser.path,'/')=0;browser.cursor=0;load();return true;
}
const FileBrowser *files_view(void) {return &browser;}
const FileEntry *files_selected(void)
{
    return browser.cursor<browser.total?&browser.rows[browser.cursor-browser.top]:NULL;
}
bool files_path(char *out,unsigned size)
{
    const FileEntry *e=files_selected();
    return e && snprintf(out,size,"%s/%s",browser.path,e->name)<size;
}
bool files_enter(void)
{
    char path[sizeof browser.path];
    const FileEntry *e=files_selected();
    if (!e || !e->folder || !files_path(path,sizeof path)) return false;
    strcpy(browser.path,path);browser.cursor=0;load();return true;
}
