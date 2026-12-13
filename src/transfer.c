#include "transfer.h"
#include "transfer_files.h"
#include "locale_ui.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include "esp_random.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROOT TRANSFER_ROOT
enum {TRANSFER_BLOCK=8192};


static httpd_handle_t server;
static atomic_bool changed,busy;
extern const char page[] asm("_binary_transfer_html_start");

static esp_err_t error(httpd_req_t *req,const char *status,const char *msg)
{
    httpd_resp_set_status(req,status);
    httpd_resp_set_type(req,"text/plain; charset=UTF-8");
    return httpd_resp_sendstr(req,ui_tr(msg));
}
static bool local_host(httpd_req_t *req)
{
    char host[32],expected[24];
    esp_netif_ip_info_t ip;
    esp_netif_t *iface=esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if(!iface)iface=esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!iface || httpd_req_get_hdr_value_str(req,"Host",host,sizeof host)!=ESP_OK ||
        esp_netif_get_ip_info(iface,&ip)!=ESP_OK) return false;
    snprintf(expected,sizeof expected,IPSTR,IP2STR(&ip.ip));
    if (!strcmp(host,expected)) return true;
    strcat(expected,":80");
    return !strcmp(host,expected);
}
static esp_err_t home(httpd_req_t *req)
{
    if (!local_host(req)) return error(req,"403 Forbidden","请使用设备显示的局域网地址");
    httpd_resp_set_type(req,"text/html; charset=UTF-8");
    const char *tag=strstr(page,"zh-CN");
    if (!ui_english() || !tag) return httpd_resp_sendstr(req,page);
    if (httpd_resp_send_chunk(req,page,tag-page)!=ESP_OK ||
        httpd_resp_sendstr_chunk(req,"en")!=ESP_OK ||
        httpd_resp_sendstr_chunk(req,tag+5)!=ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(req,NULL,0);
}
static int hex(char c)
{
    if (c>='0' && c<='9') return c-'0';
    c=tolower((unsigned char)c);
    return c>='a' && c<='f'?c-'a'+10:-1;
}
static bool path_of(httpd_req_t *req,char *path,size_t cap,bool allow_root)
{
    const char *p=strchr(req->uri,'?');
    if (!p || !local_host(req)) return false;
    size_t n=strlen(ROOT);
    strcpy(path,ROOT);
    if (!*++p) return allow_root;
    path[n++]='/';
    while (*p) {
        unsigned char c=*p++;
        if (c=='%') {
            if (!p[0] || !p[1] || hex(p[0])<0 || hex(p[1])<0) return false;
            c=(hex(p[0])<<4)|hex(p[1]);p+=2;
            if (!c) return false;
        }
        if (n+1>=cap) return false;
        path[n++]=c;
    }
    path[n]=0;
    return transfer_valid_path(path,allow_root);
}
static esp_err_t file_error(httpd_req_t *req,int code)
{
    switch (code) {
    case EEXIST: return error(req,"409 Conflict","目标目录中已有同名项目");
    case ENOENT: case ENOTDIR: return error(req,"404 Not Found","文件或目录已不存在");
    case EACCES: case EBUSY: case EROFS: return error(req,"403 Forbidden","项目正在使用或无法写入");
    case ENOSPC: return error(req,"507 Insufficient Storage","存储卡空间不足");
    case EINVAL: case ENAMETOOLONG: return error(req,"400 Bad Request","名称或目标路径无效");
    default: return error(req,"500 File Operation Failed","存储卡操作失败，请刷新目录");
    }
}
static esp_err_t manage(httpd_req_t *req)
{
    char src[TRANSFER_PATH],dst[TRANSFER_PATH],header[4];
    if (httpd_req_get_hdr_value_str(req,"X-Zomzz-Action",header,sizeof header)!=ESP_OK ||
        strcmp(header,"1") || !path_of(req,src,sizeof src,false))
        return error(req,"400 Bad Request","操作请求无效");
    bool move=!strncmp(req->uri,"/move?",6),copy=!strncmp(req->uri,"/copy?",6);
    if (move || copy) {
        size_t pos=strlen(ROOT "/"),left=req->content_len;
        if (!left || left>=sizeof dst-pos) return file_error(req,EINVAL);
        memcpy(dst,ROOT "/",pos);
        while (left) {
            int n=httpd_req_recv(req,dst+pos,left);
            if (n<=0 || memchr(dst+pos,0,n)) return file_error(req,EINVAL);
            pos+=n;left-=n;
        }
        dst[pos]=0;
    } else if (req->content_len) return file_error(req,EINVAL);
    busy=true;
    bool partial=false;
    int err;
    if (move || copy) err=transfer_relocate(src,dst,copy);
    else if (!strncmp(req->uri,"/mkdir?",7)) err=transfer_make_dir(src);
    else err=transfer_delete(src,&partial);
    if (!err || partial) changed=true;
    busy=false;
    if (partial && err) return error(req,"409 Conflict","部分内容已删除，请刷新后重试");
    return err?file_error(req,err):httpd_resp_sendstr(req,"OK");
}
static esp_err_t entries(httpd_req_t *req)
{
    char path[512],entry[800];
    if (!path_of(req,path,sizeof path,true)) return error(req,"400 Bad Request","目录无效");
    DIR *d=opendir(path);
    if (!d) return error(req,"404 Not Found","找不到目录");
    httpd_resp_set_type(req,"application/json; charset=UTF-8");
    esp_err_t e=httpd_resp_sendstr_chunk(req,"[");
    bool first=true;
    struct dirent *f;
    while (e==ESP_OK) {
        errno=0;f=readdir(d);
        if (!f) {if (errno) e=ESP_FAIL;break;}
        if (!strcmp(f->d_name,".") || !strcmp(f->d_name,"..")) continue;
        snprintf(entry,sizeof entry,"%s/%s",path,f->d_name);
        struct stat st;
        if (stat(entry,&st)) continue;
        // FAT excludes quotes, backslashes and control characters.
        if (strpbrk(f->d_name,"\"\\") || strcspn(f->d_name,"\n\r\t")!=strlen(f->d_name)) continue;
        snprintf(entry,sizeof entry,"%s{\"name\":\"%s\",\"dir\":%s,\"size\":%lld}",
            first?"":",",f->d_name,S_ISDIR(st.st_mode)?"true":"false",(long long)st.st_size);
        e=httpd_resp_sendstr_chunk(req,entry);first=false;
    }
    closedir(d);
    if (e==ESP_OK) e=httpd_resp_sendstr_chunk(req,"]");
    return e==ESP_OK?httpd_resp_send_chunk(req,NULL,0):e;
}
static esp_err_t download(httpd_req_t *req)
{
    char path[512],small[2048];
    if (!path_of(req,path,sizeof path,false)) return error(req,"400 Bad Request","文件名无效");
    struct stat st;
    int fd=stat(path,&st)==0 && S_ISREG(st.st_mode)?open(path,O_RDONLY):-1;
    if (fd<0) return error(req,"404 Not Found","文件不存在");
    httpd_resp_set_type(req,"application/octet-stream");
    httpd_resp_set_hdr(req,"Content-Disposition","attachment");
    esp_err_t e=ESP_OK;
    char *large=malloc(TRANSFER_BLOCK);
    char *buf=large?large:small;
    size_t capacity=large?TRANSFER_BLOCK:sizeof small;
    ssize_t n;
    busy=true;
    while ((n=read(fd,buf,capacity))>0) {
        e=httpd_resp_send_chunk(req,buf,n);
        if (e!=ESP_OK) break;
    }
    if (n<0) e=ESP_FAIL;
    close(fd);free(large);busy=false;
    return e==ESP_OK?httpd_resp_send_chunk(req,NULL,0):e;
}
static esp_err_t upload(httpd_req_t *req)
{
    char path[512],small[2048],header[4];
    if (httpd_req_get_hdr_value_str(req,"X-Zomzz-Upload",header,sizeof header)!=ESP_OK || strcmp(header,"1") ||
        !path_of(req,path,sizeof path,false)) return error(req,"400 Bad Request","上传请求无效");
    int err=transfer_check_parent(path);
    if (err) return file_error(req,err);
    struct stat st;
    if (stat(path,&st)==0) return error(req,"409 Conflict","已有同名文件");
    char temp[540];
    snprintf(temp,sizeof temp,"%.*s/Z%07lx.TMP",(int)(strrchr(path,'/')-path),path,
             (unsigned long)(esp_random()&0xfffffff));
    int fd=open(temp,O_WRONLY|O_CREAT|O_EXCL,0666);
    if (fd<0) return error(req,"507 Insufficient Storage","存储卡无法写入");
    char *large=malloc(TRANSFER_BLOCK);
    char *buf=large?large:small;
    size_t capacity=large?TRANSFER_BLOCK:sizeof small;
    busy=true;
    size_t left=req->content_len;
    bool complete=true;
    while (left && complete) {
        size_t block=left<capacity?left:capacity;
        size_t filled=0;
        // Network reads may end mid-sector. Accumulate one block before writing.
        while (filled<block) {
            int n=httpd_req_recv(req,buf+filled,block-filled);
            if (n<=0) {complete=false;break;}
            filled+=n;
        }
        if (complete && write(fd,buf,block)!=(ssize_t)block) complete=false;
        if (complete) left-=block;
    }
    bool ok=close(fd)==0 && complete && rename(temp,path)==0;
    free(large);
    if (!ok) unlink(temp); else changed=true;
    busy=false;
    return ok?httpd_resp_sendstr(req,"OK"):error(req,"500 Transfer Failed","上传中断或存储卡空间不足");
}
bool transfer_start(void)
{
    if (server) return true;
    struct stat st;
    if (stat(ROOT,&st) || !S_ISDIR(st.st_mode)) return false;
    httpd_config_t cfg=HTTPD_DEFAULT_CONFIG();cfg.stack_size=8192;cfg.max_open_sockets=3;cfg.lru_purge_enable=true;
    if (httpd_start(&server,&cfg)!=ESP_OK) {server=NULL;return false;}
    const httpd_uri_t routes[]={{.uri="/",.method=HTTP_GET,.handler=home},{.uri="/list",.method=HTTP_GET,.handler=entries},
        {.uri="/file",.method=HTTP_GET,.handler=download},{.uri="/upload",.method=HTTP_POST,.handler=upload},
        {.uri="/mkdir",.method=HTTP_POST,.handler=manage},{.uri="/delete",.method=HTTP_POST,.handler=manage},
        {.uri="/move",.method=HTTP_POST,.handler=manage},{.uri="/copy",.method=HTTP_POST,.handler=manage}};
    for (unsigned i=0;i<sizeof routes/sizeof routes[0];i++) if (httpd_register_uri_handler(server,&routes[i])!=ESP_OK) {transfer_stop();return false;}
    return true;
}
void transfer_stop(void) {if (server) {httpd_stop(server);server=NULL;}}
bool transfer_busy(void) {return atomic_load(&busy);}
bool transfer_changed(void) {return atomic_load(&changed);}
