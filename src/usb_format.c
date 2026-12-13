#include "usb_format.h"
#include <string.h>

bool usb_stereo_format(const uint8_t *p,size_t length,UsbFormat *result)
{
    const uint8_t *end=p+length;
    uint8_t terminal_clock[256]={0}, clock_controls[256]={0}, control=0;
    UsbFormat alt={0};
    bool ac=false,as=false,pcm=false,stereo=false;
    unsigned terminal=0,sync=0;
    for (;;) {
        bool boundary=p==end || (end-p>=2 && p[1]==4);
        if (boundary && as && pcm && stereo && alt.endpoint && terminal_clock[terminal] &&
            (sync==2 || sync==3 || (sync==1 && alt.feedback))) {
            alt.clock=terminal_clock[terminal];
            uint8_t access=clock_controls[alt.clock]&3;
            if (access==1 || access==3) {
                alt.clock_writable=access==3;
                *result=alt;
                return true;
            }
        }
        if (end-p<2 || p[0]<2 || end-p<p[0]) return false;
        if (p[1]==4 && p[0]>=9) {
            ac=p[5]==1 && p[6]==1 && p[7]==0x20;
            as=p[5]==1 && p[6]==2 && p[7]==0x20 && p[3]!=0;
            if (ac) {
                control=p[2];memset(terminal_clock,0,sizeof terminal_clock);
                memset(clock_controls,0,sizeof clock_controls);
            }
            alt=(UsbFormat){.control=control,.iface=p[2],.alt=p[3]};
            terminal=sync=0;pcm=stereo=false;
        } else if (p[1]==0x24 && p[0]>=3) {
            if (ac && p[2]==2 && p[0]>=17) terminal_clock[p[3]]=p[7];
            if (ac && p[2]==10 && p[0]>=8) clock_controls[p[3]]=p[5];
            if (as && p[2]==1 && p[0]>=16) {terminal=p[3];stereo=p[5]==1 && (p[6]&1) && p[10]==2;}
            if (as && p[2]==2 && p[0]>=6) pcm=p[3]==1 && p[4]==2 && p[5]==16;
        } else if (as && p[1]==5 && p[0]>=7 && (p[3]&3)==1) {
            unsigned mps=p[4]|p[5]<<8;
            if (!(p[2]&128) && (p[3]>>4)==0 && p[6]==1 && mps>=192 && mps<=600) {
                alt.endpoint=p[2];alt.max_packet=mps;sync=(p[3]>>2)&3;
            }
            if ((p[2]&128) && (p[3]>>4)==1 && mps>=3 && mps<=4 && p[6]>=1 && p[6]<=5) {
                alt.feedback=p[2];alt.feedback_bytes=mps;
            }
        }
        p+=p[0];
    }
}
