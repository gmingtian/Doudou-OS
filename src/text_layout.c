#include "text_layout.h"
#include <string.h>
size_t text_glyph(const char *s,size_t size,uint32_t *code)
{
    if (!size) return 0;
    const unsigned char *p=(const unsigned char*)s;
    unsigned a=p[0],n=a<128?1:a>=194 && a<224?2:a>=224 && a<240?3:a>=240 && a<=244?4:0;
    if (!n || n>size) return 0;
    uint32_t c=n==1?a:(a&((1u<<(7-n))-1));
    for(unsigned i=1;i<n;i++){if((p[i]&192)!=128)return 0;c=(c<<6)|(p[i]&63);}
    if ((n==3 && c<2048) || (n==4 && c<65536) || c>0x10ffff || (c>=0xd800 && c<=0xdfff)) return 0;
    *code=c;return n;
}
unsigned text_width(uint32_t c) {return c<128 || (c>=0xff61 && c<=0xff9f)?1:2;}
size_t text_line(const char *s,size_t size,char *out,unsigned *cells)
{
    unsigned width=0;size_t pos=0,used=0;
    while(pos<size){
        if(s[pos]=='\n' || s[pos]=='\r'){pos+=s[pos]=='\r' && pos+1<size && s[pos+1]=='\n'?2:1;break;}
        uint32_t cp='?';size_t n=text_glyph(s+pos,size-pos,&cp);
        unsigned w=text_width(cp);
        if(width+w>TEXT_CELLS)break;
        if(out){
            if(!n || cp<32)out[used++]=n?' ':'?';
            else {memcpy(out+used,s+pos,n);used+=n;}
        }
        width+=w;pos+=n?n:1;
    }
    if(out)out[used]=0;
    if(cells)*cells=width;
    return pos;
}
