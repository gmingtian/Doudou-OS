#pragma once
#include "locale_ui.h"
#include <M5GFX.h>
#include "theme.hpp"

inline void draw_disk_screen(lgfx::LovyanGFX &d,const char *status,const char *hint,unsigned accent=0)
{
    d.fillScreen(0x101c25u);
    d.setTextColor(palettes[accent].accent);d.drawString(ui_tr("U 盘模式"),8,7,&fonts::efontCN_16);
    d.drawFastHLine(0,30,240,0x30444bu);
    d.setTextColor(0xf2f4e9u);d.drawString(ui_tr(status),8,51,&fonts::efontCN_16);
    d.setTextColor(0xa8bcc2u);d.drawString(ui_tr(hint),8,92,&fonts::efontCN_16);
}
