#pragma once
#include "locale_ui.h"
#include <M5GFX.h>
#include <cstring>

namespace clock_faces {
inline void astronaut(lgfx::LovyanGFX &d,int x,int y,uint32_t accent) {
    // Original two-pixel sprite. The visor and suit stay distinct on the 8-bit canvas.
    static const char *sprite[]={
        "       wwwwww       ","      wllllllww     ","     wlkkkkkkklw    ",
        "    wlkkkahhkkklw   ","    wlkkhhkkkkklw   ","    wlkkkkkkkkklw   ",
        "     wlaaaaaaalw    ","   bbbwwllllwww     ","  bllbwwwwwwwwww    ",
        "  bllwllwssswllww   ","  bllwllwasawwlwlw  ","  bllwllwsssw wlww  ",
        "   bbwllwwwww  ww   ","     wlllwwllw      ","     wlllw wllw     ",
        "    wwllww  wllww   ","   waaaaw   waaaaw  ","   wwwww     wwww   "};
    for (int r=0;r<18;r++) for (int c=0;sprite[r][c];c++) {
        char p=sprite[r][c];
        if (p==' ') continue;
        uint32_t color=p=='w'?0xf3f5e9:p=='l'?0xb0c6d6:p=='b'?0x63809a:
            p=='a'?accent:p=='h'?0xccf6ff:p=='s'?0x476076:0x17243a;
        if(accent==3)color=p=='k'?0:p=='a'||p=='h'?3:p=='w'||p=='l'?1:2;
        d.fillRect(x+c*2,y+r*2,2,2,color);
    }
}
inline void segment_digit(lgfx::LovyanGFX &d,int x,int y,char digit,uint32_t on) {
    static constexpr uint8_t masks[]={0x3f,0x06,0x5b,0x4f,0x66,0x6d,0x7d,0x07,0x7f,0x6f};
    const unsigned mask=(digit>='0' && digit<='9')?masks[digit-'0']:0x40;
    const int bars[][4]={{4,0,16,4},{20,4,4,15},{20,23,4,15},{4,38,16,4},
                         {0,23,4,15},{0,4,4,15},{4,19,16,4}};
    for (int i=0;i<7;i++) {
        const auto &b=bars[i];
        d.fillRoundRect(x+b[0],y+b[1],b[2],b[3],1,(mask>>i&1)?on:on<=3?2:0x252e35u);
    }
}
inline void face(lgfx::LovyanGFX &d,const char *stamp,unsigned style,unsigned tick,bool awake,const char *notice,
                 uint32_t ink,uint32_t accent,uint32_t white,uint32_t muted) {
    const bool valid=strlen(stamp)==19;
    char hm[6]="--:--",sec[3]="--",date[11]="";
    if (valid) {memcpy(hm,stamp+11,5);memcpy(sec,stamp+17,2);memcpy(date,stamp,10);}
    const char *names[]={ui_tr("太空人"),ui_tr("翻页钟"),ui_tr("数码管")};
    d.setTextColor(muted);
    if (notice) d.drawString(notice,8,24,&fonts::efontCN_16);
    else if (valid) d.drawString(date,8,24,&fonts::Font2);
    else d.drawString(ui_tr("回车设置时间"),8,24,&fonts::efontCN_16);
    d.setTextColor(accent);d.drawRightString(names[style],232,24,&fonts::efontCN_16);
    if (style==0) {
        static constexpr int stars[][2]={{154,47},{174,55},{218,49},{232,73},{151,90},{224,98},{166,81},{179,96}};
        for (auto &pt:stars) d.drawPixel(pt[0],pt[1],muted);
        int drift=(tick/450)%8;
        astronaut(d,173,48+(drift<4?drift:7-drift),accent);
        d.drawEllipse(196,94,22,2,accent==3?2:0x395365u);
        d.setTextColor(white);d.drawString(hm,7,53,&fonts::Font6);
        d.setTextColor(accent);d.drawString(sec,137,76,&fonts::Font2);
    } else if (style==1) {
        int xs[]={13,65,124,176};
        for (int i=0;i<4;i++) {
            int x=xs[i];char digit[2]={hm[i+(i>=2)],0};
            d.fillRoundRect(x,44,49,55,4,accent==3?2:0x354656u);
            d.fillRect(x+1,72,47,24,accent==3?2:0x253543u);
            d.setTextColor(white);d.drawCenterString(digit,x+24,47,&fonts::Font6);
            d.drawFastHLine(x,71,49,ink);
        }
        d.fillRect(117,63,3,3,accent);d.fillRect(117,79,3,3,accent);
    } else {
        int x=20;
        const char digits[]={hm[0],hm[1],hm[3],hm[4],sec[0],sec[1]};
        for (int i=0;i<6;i++) {
            segment_digit(d,x,51,digits[i],i<4?accent:white);x+=30;
            if (i==1 || i==3) {
                d.fillCircle(x+1,64,2,muted);d.fillCircle(x+1,82,2,muted);x+=14;
            }
        }
    }
    d.setTextColor(muted);d.drawString(ui_tr("左右换盘"),8,114,&fonts::efontCN_16);
    d.drawString(ui_tr("S 校时"),84,114,&fonts::efontCN_16);
    d.setTextColor(awake?accent:muted);
    d.drawRightString(awake?ui_tr("Tab 常亮 开"):ui_tr("Tab 常亮 关"),232,114,&fonts::efontCN_16);
}
}
