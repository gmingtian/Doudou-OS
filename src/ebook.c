#include "ebook.h"
#include "text_layout.h"
#include "nvs.h"
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>

static FILE *book;
static BookPage page;
static long begin,end,first_byte,length;
static char bookmark[16];
static uint64_t file_id;
static bool dirty;
typedef struct {uint64_t id;int64_t length,offset,modified;} Mark;
static int64_t modified;

static long read_line(char *out,long pos)
{
    char data[TEXT_LOOKAHEAD];
    if (fseek(book,pos,SEEK_SET)) {if(out)*out=0;return pos;}
    size_t n=fread(data,1,sizeof data,book);
    return pos+text_line(data,n,out,NULL);
}
static void render(long offset)
{
    begin=end=offset;
    for (unsigned i=0;i<BOOK_LINES;i++) end=read_line(page.lines[i],end);
    page.first=begin==first_byte;page.last=end>=length;
    page.percent=page.last?100:(uint64_t)(begin-first_byte)*100/(length-first_byte);
}
bool book_open(const char *path)
{
    book_close();
    struct stat st;
    if (stat(path,&st) || !S_ISREG(st.st_mode) || !(book=fopen(path,"rb"))) return false;
    length=st.st_size;modified=st.st_mtime;
    unsigned char bom[3]={0};
    first_byte=fread(bom,1,3,book)==3 && !memcmp(bom,"\xef\xbb\xbf",3)?3:0;
    const char *leaf=strrchr(path,'/');snprintf(page.title,sizeof page.title,"%s",leaf?leaf+1:path);
    char *dot=strrchr(page.title,'.');if(dot)*dot=0;
    file_id=14695981039346656037ULL;
    for (const unsigned char *p=(const unsigned char *)path;*p;p++) file_id=(file_id ^ *p)*1099511628211ULL;
    snprintf(bookmark,sizeof bookmark,"b%013llx",(unsigned long long)(file_id&0xfffffffffffffULL));
    long offset=first_byte;
    nvs_handle_t h;
    if (nvs_open("reading",NVS_READONLY,&h)==ESP_OK) {
        Mark m;size_t n=sizeof m;
        if (nvs_get_blob(h,bookmark,&m,&n)==ESP_OK && n==sizeof m && m.id==file_id &&
            m.modified==modified && m.length==length && m.offset>=first_byte && m.offset<length) offset=m.offset;
        nvs_close(h);
    }
    render(offset);dirty=false;return true;
}
bool book_turn(int direction)
{
    if (!book) return false;
    if (direction>0) {
        if (page.last) return false;
        render(end);
    } else {
        if (page.first) return false;
        // Begin at a paragraph boundary, so wrapped lines match the forward layout.
        // Read blocks backwards until there are enough preceding complete lines.
        long at=begin,anchor=first_byte;
        char block[512];unsigned breaks=0;
        while (at>first_byte && breaks<=BOOK_LINES) {
            size_t n=at-first_byte>(long)sizeof block?sizeof block:(size_t)(at-first_byte);
            at-=n;fseek(book,at,SEEK_SET);
            if (fread(block,1,n,book)!=n) return false;
            for (size_t i=n;i>0;i--) if (block[i-1]=='\n' && ++breaks>BOOK_LINES) {anchor=at+i;break;}
        }
        long recent[BOOK_LINES]={0},pos=anchor;
        unsigned lines=0;
        while(pos<begin) {
            recent[lines++%BOOK_LINES]=pos;
            long next=read_line(NULL,pos);
            if(next<=pos) return false;
            pos=next;
        }
        render(lines<BOOK_LINES?first_byte:recent[lines%BOOK_LINES]);
    }
    dirty=true;return true;
}
bool book_save(void)
{
    if (!dirty) return true;
    nvs_handle_t h;
    if (nvs_open("reading",NVS_READWRITE,&h)!=ESP_OK) return false;
    Mark m={file_id,length,begin,modified};
    bool ok=nvs_set_blob(h,bookmark,&m,sizeof m)==ESP_OK && nvs_commit(h)==ESP_OK;
    nvs_close(h);if(ok) dirty=false;return ok;
}
void book_close(void)
{
    if(book) {book_save();fclose(book);book=NULL;}
}
const BookPage *book_page(void) {return &page;}
