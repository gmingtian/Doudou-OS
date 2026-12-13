#pragma once
#include <M5GFX.h>
#include <algorithm>
#include "theme.hpp"

// Doudou peeks over the yellow box, rests a paw on its edge, then blinks.
inline void draw_boot_frame(lgfx::LovyanGFX &d,int frame,unsigned accent=0)
{
    constexpr uint32_t bg=0x101924,fur=0xf3e8d5,stripes=0xb5a18d,box=0xffbd44;
    const uint32_t accent_color=palettes[accent%4].accent;
    d.fillScreen(bg);
    int lift=std::max(0,11-frame);
    int dy=lift*lift/3;
    d.setClipRect(60,6,120,68);
    auto curve=[&](int x1,int y1,int xc,int yc,int x2,int y2,uint32_t color) {
        d.drawBezier(x1,y1+dy,xc,yc+dy,x2,y2+dy,color);
        d.drawBezier(x1,y1+dy+1,xc,yc+dy+1,x2,y2+dy+1,color);
    };
    curve(87,46,84,24,87,11,fur);curve(87,11,98,16,104,29,fur);
    curve(104,29,120,22,136,29,fur);curve(136,29,148,13,155,11,fur);
    curve(155,11,157,26,153,42,fur);curve(153,42,166,65,147,73,fur);
    curve(87,45,77,60,89,73,fur);
    curve(90,19,91,28,94,32,stripes);curve(150,18,147,22,145,30,stripes);
    curve(110,29,112,32,113,39,stripes);curve(119,27,122,31,119,37,stripes);
    curve(130,29,128,34,126,38,stripes);
    curve(84,52,88,55,94,55,stripes);curve(84,60,89,62,94,61,stripes);
    curve(156,50,152,53,146,54,stripes);curve(156,58,151,61,146,60,stripes);
    for (int x:{104,136}) {
        if (frame==16 || frame==17) curve(x-6,50,x,53,x+6,49,fur);
        else {
            int ry=(frame==15 || frame==18)?4:7;
            d.fillEllipse(x,48+dy,7,ry,box);d.fillEllipse(x+1,48+dy,5,std::max(2,ry-1),bg);
            d.fillCircle(x-2,46+dy,1,fur);
        }
    }
    curve(95,62,86,58,75,56,stripes);curve(94,65,83,64,73,66,stripes);
    curve(144,61,153,57,164,55,stripes);curve(145,65,155,63,166,65,stripes);
    d.fillTriangle(116,57+dy,124,57+dy,120,61+dy,fur);
    curve(120,61,119,66,115,65,fur);curve(120,61,122,66,125,64,fur);
    d.clearClipRect();
    d.drawFastHLine(67,74,103,box);
    d.drawLine(169,74,178,67,box);d.drawLine(169,74,169,81,box);
    if (frame>=8) {
        int py=std::max(0,13-frame);
        d.fillEllipse(98,73+py,9,6,bg);
        d.drawEllipse(98,73+py,9,6,fur);d.drawEllipse(98,73+py,8,5,fur);
        d.drawFastVLine(95,74+py,4,stripes);d.drawFastVLine(100,75+py,3,stripes);
    }
    if (frame>=5) {
        const char *name="Doudou OS";
        d.setTextColor(fur);
        d.setClipRect(43,89,std::min(157,(frame-4)*18),32);
        d.drawCenterString(name,120,88,&fonts::Font4);d.clearClipRect();
        d.fillRoundRect(102,119,36,2,1,0x32404aU);
        d.drawFastHLine(102,119,std::min(36,(frame-4)*2),accent_color);
    }
}
