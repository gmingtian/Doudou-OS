#include <M5Unified.h>
#include <atomic>
#include "interface.h"
#include "toolbox.h"
#include "locale_ui.h"
#include "theme.hpp"
#include "clock_faces.hpp"
#include <cmath>
#include "update.h"
#include "lyrics.hpp"
#include "duration.h"
#include "artwork.hpp"
#include "freertos/queue.h"
#include <algorithm>
#include <cstring>

static QueueHandle_t views, duration_requests, duration_results;
struct Timing {size_t id;unsigned generation; char path[520]; unsigned ms; void (*run)(void*); void *arg;};
static unsigned metadata_ms;
static bool media_worker_ready;
bool media_worker_submit(void (*run)(void *),void *arg)
{
    Timing t{};t.run=run;t.arg=arg;
    return media_worker_ready && xQueueSend(duration_requests,&t,0)==pdTRUE;
}
static void duration_task(void *)
{
    for (;;) {
        Timing timing;
        xQueueReceive(duration_requests,&timing,portMAX_DELAY);
        if(timing.run){timing.run(timing.arg);continue;}
        timing.ms=media_duration_ms(timing.path);
        xQueueOverwrite(duration_results,&timing);
    }
}
static M5Canvas cover(&M5.Display);
static M5Canvas frame(&M5.Display);
static lgfx::LovyanGFX *surface;
static Lyrics lyrics;
static bool tile_ok, has_cover;
static char title[256];
static const char *ext="";
static uint32_t ink=0x101c25,white=0xf2f4e9,muted=0xa8bcc2,line=0x30444b;
static uint32_t teal=palettes[0].accent, selection=palettes[0].selection;
static const auto font=&fonts::efontCN_16;

static void label(int x,int y,const char *s,uint32_t color,int width=240,int shift=0)
{
    auto &d=*surface;
    d.setClipRect(x,y,width,18);
    d.setTextColor(color);
    d.drawString(s,x-shift,y,font);
    d.clearClipRect();
}

// Derive the title from the current view, even if the track advanced
// while the cover and lyrics were not being refreshed on the home screen.
static void home_title(const char *path,char *out,size_t capacity)
{
    const char *leaf=strrchr(path,'/');
    leaf=leaf?leaf+1:path;
    const char *suffix=strrchr(leaf,'.');
    size_t n=suffix && suffix!=leaf?(size_t)(suffix-leaf):strlen(leaf);
    if(n>=capacity)n=capacity-1;
    memcpy(out,leaf,n);out[n]=0;
}

static void change_track(const char *name)
{
    const char *leaf=strrchr(name,'/');
    snprintf(title,sizeof title,"%.255s",leaf?leaf+1:name);
    char *suffix=strrchr(title,'.');
    ext=suffix ? suffix+1 : "";
    if (suffix) *suffix=0;
    char audio[520], base[520], lrc[530];
    snprintf(audio,sizeof audio,"/sd/Music/%s",name);
    snprintf(base,sizeof base,"%s",audio);
    if (char *dot=strrchr(base,'.')) *dot=0;
    snprintf(lrc,sizeof lrc,"%s.lrc",base);
    lyrics.load(lrc);
    if (tile_ok) cover.fillScreen(ink);
    has_cover=tile_ok && artwork::load(cover,audio,base);
}

static void cover_tile(int x,int y)
{
    auto &d=*surface;
    if (has_cover) {cover.pushSprite(&d,x,y);return;}
    // A record sleeve for tracks without artwork.
    d.fillRect(x,y,64,64,0x234440u);
    for (int r:{26,22,18,14}) d.drawCircle(x+33,y+32,r,0x578072u);
    d.fillCircle(x+33,y+32,9,teal);
    d.fillCircle(x+33,y+32,2,ink);
}

static int scroll(const char *s,int width,uint32_t tick)
{
    int hidden=surface->textWidth(s,font)-width;
    if (hidden<=0) return 0;
    int pos=(tick/45)%(hidden+60);
    return std::clamp(pos-25,0,hidden);
}

static int lyric_shift(const PlayerView &v,const char *line,int width)
{
    return lyrics.shift((int)surface->textWidth(line,font)-width,v.ms,v.total_ms?v.total_ms:metadata_ms);
}

static void draw_battery(int battery)
{
    auto &d=*surface;
    constexpr int x=192, y=2, width=38, height=17;
    constexpr int inner_width=width-4;
    const int percent=std::clamp(battery,0,100);
    const int filled=(inner_width*percent+50)/100;
    d.drawRoundRect(x,y,width,height,3,muted);
    d.fillRoundRect(x+width,y+5,3,7,1,muted);
    if (filled) d.fillRect(x+2,y+2,filled,height-4,teal);

    char text[8]="--";
    if (battery>=0) snprintf(text,sizeof text,"%d%%",percent);
    const auto digits=&fonts::Font2;
    const int left=x+(width-d.textWidth(text,digits))/2;
    d.setTextColor(white);
    d.drawString(text,left,y,digits);
    if (filled) {
        d.setClipRect(x+2,y+2,filled,height-4);
        d.setTextColor(ink);
        d.drawString(text,left,y,digits);
        d.clearClipRect();
    }
}

static void mode_icon(const PlayerView &v)
{
    auto &d=*surface;
    const int offset=v.usb?4:0;
    // The small M is the keyboard shortcut for the adjacent playback mode.
    d.drawFastVLine(139-offset,7,7,muted);d.drawFastVLine(145-offset,7,7,muted);
    d.drawLine(139-offset,7,142-offset,10,muted);d.drawLine(142-offset,10,145-offset,7,muted);
    int x=150-offset;
    if(v.play_mode==1){
        d.drawLine(x,6,x+3,6,teal);d.drawLine(x+3,6,x+10,14,teal);
        d.drawLine(x,14,x+3,14,teal);d.drawLine(x+3,14,x+10,6,teal);
        d.fillTriangle(x+9,3,x+14,6,x+9,9,teal);
        d.fillTriangle(x+9,11,x+14,14,x+9,17,teal);
    }else if(v.play_mode==2){
        d.drawRoundRect(x,5,15,11,3,teal);
        d.fillRect(x+8,3,7,5,ink);d.fillTriangle(x+9,2,x+13,5,x+9,8,teal);
        d.drawFastVLine(x+7,8,5,teal);d.drawPixel(x+6,9,teal);
    }else{
        for(int y=5;y<=15;y+=5){d.drawPixel(x,y,teal);d.drawFastHLine(x+3,y,y==15?5:9,teal);}
        d.fillTriangle(x+10,11,x+15,14,x+10,17,teal);
    }
}
static void output_icon(bool usb)
{
    auto &d=*surface;
    const int x=171;
    if(usb){
        d.fillRoundRect(166,5,21,11,2,teal);
        static constexpr uint8_t letters[3][7]={
            {30,17,17,17,17,17,30},
            {14,17,17,31,17,17,17},
            {15,16,16,16,16,16,15}
        };
        for(int i=0;i<3;i++)for(int row=0;row<7;row++)for(int bit=0;bit<5;bit++)
            if(letters[i][row]&(16>>bit))d.drawPixel(168+i*6+bit,7+row,ink);
    }else{
        d.fillRect(x,8,4,5,teal);d.fillTriangle(x+3,8,x+8,4,x+8,16,teal);
        d.drawLine(x+11,7,x+13,9,teal);d.drawFastVLine(x+13,9,3,teal);d.drawLine(x+13,12,x+11,14,teal);
    }
}

static void wifi_icon(int x,bool online)
{
    auto &d=*surface;
    uint32_t color=online?teal:muted;
    d.fillCircle(x,15,1,color);
    for(int r:{4,8,12}){
        int y=16-r;
        int w=r/3;
        d.drawFastHLine(x-w,y,2*w+1,color);
        d.drawLine(x-w,y,x-2*w,y+w-1,color);
        d.drawLine(x+w,y,x+2*w,y+w-1,color);
    }
    if(!online)d.drawLine(x-7,17,x+7,3,white);
}

static void station_star(int x,int y)
{
    auto &d=*surface;
    d.fillTriangle(x,y-6,x-4,y+5,x+1,y+2,teal);
    d.fillTriangle(x,y-6,x+4,y+5,x-1,y+2,teal);
    d.fillTriangle(x-6,y-2,x+6,y-2,x,y+3,teal);
}
static void header(const PlayerView &v,int battery)
{
    auto &d=*surface;
    if (v.page==MUSIC_MENU) {
        d.fillCircle(8,14,3,teal);d.fillCircle(16,12,3,teal);
        d.drawFastVLine(10,5,10,teal);d.drawFastVLine(18,3,10,teal);d.drawLine(10,5,18,3,teal);
    } else if (v.page==RADIO_STATIONS || v.page==RADIO_PLAYER) {
        d.fillCircle(12,7,2,teal);d.drawLine(12,10,8,17,teal);d.drawLine(12,10,16,17,teal);
        d.drawLine(7,3,5,6,teal);d.drawFastVLine(5,6,4,teal);d.drawLine(5,10,7,12,teal);
        d.drawLine(17,3,19,6,teal);d.drawFastVLine(19,6,4,teal);d.drawLine(19,10,17,12,teal);
    } else if (v.page==RECORDER) {
        d.drawCircle(12,10,5,teal);d.fillCircle(12,10,2,v.recording?0xff655du:teal);
    } else if (v.page==LEVEL) {
        d.drawCircle(12,10,6,teal);d.fillCircle(12,10,2,teal);
    } else if (v.page==IR_REMOTE || v.page==IR_FILES) {
        d.drawRoundRect(9,3,7,15,2,teal);d.drawFastHLine(11,7,3,teal);
    } else if (v.page==DIGITAL_CLOCK) {
        d.drawCircle(12,10,6,teal);d.drawFastVLine(12,6,5,teal);d.drawFastHLine(12,10,3,teal);
    } else if (v.page==TOOLBOX || v.page==CALCULATOR || v.page==POMODORO || v.page==TIMERS) {
        d.drawRoundRect(4,7,16,10,2,teal);d.drawRoundRect(8,3,8,5,2,teal);
        d.drawFastHLine(5,11,14,teal);d.drawFastVLine(12,10,4,teal);
    } else if (v.page!=HOME_SCREEN) {
        if (v.paused) {d.fillRect(8,6,3,9,teal);d.fillRect(14,6,3,9,teal);}
        else d.fillTriangle(8,5,8,16,18,10,teal);
    }
    static const char *const pages[]={"正在播放","本地音乐","歌词","主菜单","系统设置","设备信息","文件管理","存储卡","文件信息","文件传输","Wi-Fi 传输","Wi-Fi 设置","无线网络","Wi-Fi 密码","电子书","阅读","选择固件","固件更新","时间","设置时间","录音机","万能遥控器","水平仪","红外码库","数码时钟","录音列表","工具箱","计算器","番茄钟","秒表/倒计时","确认删除","记事本","编辑笔记","我的歌单","歌单曲目","歌单名称","重命名笔记","音乐中心","添加歌曲","确认操作","网络电台","电台直播","最近播放"};
    static_assert(sizeof pages/sizeof *pages==RECENT+1);
    // Show an active DAC globally and the onboard speaker only on player pages.
    const bool show_output=v.usb || v.page<=LYRICS || v.page==RADIO_PLAYER;
    const int wifi_x=v.usb?153:show_output?156:179;
    const int title_right=v.wifi_enabled?wifi_x-13:v.usb?161:show_output?166:186;
    char playing_title[150];
    if(v.page==NOW_PLAYING)snprintf(playing_title,sizeof playing_title,"%s",v.location[0]?v.location:ui_tr("正在播放"));
    if(v.page==RADIO_STATIONS){
        char pos[24];
        if(v.radio_searching)strcpy(pos,"...");
        else snprintf(pos,sizeof pos,"%u/%u",v.row_total?v.radio_page:0,(v.row_total+3)/4);
        const int page_right=std::min(166,title_right);
        const int name_right=page_right-d.textWidth(pos,&fonts::Font2)-5;
        d.setTextColor(teal);d.drawRightString(pos,page_right,2,&fonts::Font2);
        if(v.query[0]){
            if(v.radio_saved_only)station_star(30,10);
            const int start=v.radio_saved_only?40:24;
            const int width=std::max(1,name_right-start);
            label(start,2,v.query,teal,width,std::max(0,(int)d.textWidth(v.query,font)-width));
        }else label(24,2,ui_tr(v.radio_saved_only?"我的收藏":"网络电台"),white,std::max(1,name_right-24));
    }else if(v.page!=HOME_SCREEN)label(24,2,v.page==NOW_PLAYING?playing_title:ui_tr(v.page==PLAYLISTS && v.menu?"添加到歌单":pages[v.page]),white,v.page<=LYRICS?(v.usb?107:111):title_right-24);
    if (v.page==HOME_SCREEN) {
        const int clock_x=std::min(98,title_right-48);
        label(7,2,ui_tr(pages[HOME_SCREEN]),white,clock_x-11);
        if(v.clock[0])label(clock_x,2,v.clock,teal,48);
    }
    if(v.page<=LYRICS && !v.wifi_enabled)mode_icon(v);
    if(show_output)output_icon(v.usb);
    if(v.wifi_enabled)wifi_icon(wifi_x,v.online);
    draw_battery(battery);
    d.drawFastHLine(0,21,240,line);
}

static void display_view(const PlayerView &v,int batt,unsigned tick)
{
    auto &d=*surface;
    const auto &theme=palettes[v.accent%4];
    if(surface==&frame && frame.hasPalette()){
        // Four palette entries keep the radio sprite at 8,100 bytes.
        frame.setPaletteColor(0,0x101c25u);frame.setPaletteColor(1,0xf2f4e9u);
        frame.setPaletteColor(2,theme.selection);frame.setPaletteColor(3,theme.accent);
        ink=0;white=muted=1;line=selection=2;teal=3;
    }else{
        ink=0x101c25;white=0xf2f4e9;muted=0xa8bcc2;line=0x30444b;
        teal=theme.accent;selection=theme.selection;
    }
    d.fillScreen(ink);
    header(v,batt);
    int cue=(v.page==LYRICS || v.page==NOW_PLAYING)?lyrics.current(v.ms):-1;
    char s[160];
    static size_t home_track=SIZE_MAX;
    static unsigned home_since;
    bool local_home=v.page==HOME_SCREEN && !v.radio_source && !v.paused && v.count && v.song[0];
    if(!local_home)home_track=SIZE_MAX;
    if (v.page==HOME_SCREEN) {
        const char *items[HOME_APPS]={"音乐中心","文件管理","电子书","系统设置","录音机","工具箱","数码时钟","记事本"};
        for (unsigned col=0;col<2;col++) {
            unsigned i=(v.menu/2)*2+col;
            if (i>=HOME_APPS) break;
            int x=(i+1==HOME_APPS && col==0)?64:6+col*116;
            int y=30,cx=x+55,cy=y+23;
            d.fillRect(x,y,112,68,v.menu==i?selection:v.radio_source?ink:0x283441u);
            if (v.menu==i) {d.drawRect(x,y,112,68,teal);d.fillRect(x+3,y+3,12,2,teal);}
            if (i==0) {
                d.fillCircle(cx-6,cy+6,3,teal);d.fillRect(cx-4,cy-7,2,14,teal);
                d.fillRect(cx-4,cy-7,13,2,teal);d.fillRect(cx+7,cy-7,2,11,teal);d.fillCircle(cx+5,cy+4,3,teal);
            } else if (i==1) {
                d.drawRect(cx-10,cy-5,21,13,teal);d.fillRect(cx-10,cy-8,8,3,teal);
                d.drawFastHLine(cx-8,cy-2,17,teal);
            } else if (i==2) {
                d.drawRect(cx-10,cy-7,11,15,teal);d.drawRect(cx,cy-7,11,15,teal);
                d.drawFastHLine(cx-7,cy-3,5,teal);d.drawFastHLine(cx+3,cy-3,5,teal);
            } else if (i==3) {
                for (int j=0;j<3;j++) {int yy=cy-6+6*j;d.drawFastHLine(cx-10,yy,21,teal);d.fillCircle(cx-6+(j*6)%13,yy,2,teal);}
            } else if (i==4) {
                d.fillRoundRect(cx-4,cy-11,9,14,4,teal);d.drawArc(cx,cy,8,7,0,180,teal);
                d.drawFastVLine(cx,cy+7,4,teal);d.drawFastHLine(cx-5,cy+11,11,teal);
            } else if (i==5) {
                d.drawRoundRect(cx-11,cy-5,23,16,2,teal);
                d.drawRoundRect(cx-5,cy-10,11,6,2,teal);
                d.drawFastHLine(cx-10,cy+1,21,teal);d.fillRect(cx-2,cy,5,4,teal);
            } else if (i==HOME_NOTES) {
                d.drawRect(cx-8,cy-10,17,21,teal);
                for(int j=0;j<3;j++) d.drawFastHLine(cx-4,cy-5+j*5,9,teal);
            } else {
                d.drawCircle(cx,cy,11,teal);d.drawLine(cx,cy,cx,cy-8,teal);
                d.drawLine(cx,cy,cx+6,cy+3,teal);
            }
            d.setTextColor(white);d.drawCenterString(ui_tr(items[i]),cx,y+43,font);
        }
        if(v.radio_source || local_home){
            d.drawFastHLine(7,105,226,line);
            d.fillTriangle(9,114,9,124,16,119,teal);
            char name[sizeof v.song];
            if(local_home){
                home_title(v.song,name,sizeof name);
                if(home_track!=v.current){home_track=v.current;home_since=tick;}
            }
            const char *status=local_home?name:v.paused && v.hint?v.hint:v.filename;
            label(23,111,status,teal,126,scroll(status,126,local_home?tick-home_since:tick));
            label(153,111,ui_tr(local_home?"Tab 回播放":"Tab 回电台"),white,83);
        }else label(9,112,ui_tr("左右选择  上下翻页  回车打开"),muted);
    } else if (v.page==TOOLBOX) {
        for (unsigned i=0;i<TOOL_COUNT;i++) {
            int y=24+i*18;
            if (i==v.menu) d.fillRoundRect(6,y,228,18,2,selection);
            snprintf(s,sizeof s,"%u",i+1);label(13,y,s,teal,15);
            label(35,y,ui_tr(toolbox_name(i)),i==v.menu?white:muted,181);
            if (i==v.menu) label(216,y,">",teal,14);
        }
        label(9,116,ui_tr("回车打开   1~5 直达"),muted);
    } else if (v.page==CALCULATOR) {
        const char *expr=v.location[0]?v.location:"0";
        d.fillRoundRect(7,29,226,35,3,selection);
        label(13,38,expr,white,212,std::max(0,(int)d.textWidth(expr,font)-210));
        if (v.filename[0]) {
            d.setTextColor(teal);
            const lgfx::IFont *digits=&fonts::Font4;
            if ((unsigned char)v.filename[0]>=128 || d.textWidth(v.filename,digits)>216) digits=font;
            d.drawRightString(v.filename,228,72,digits);
        } else label(10,76,ui_tr("+  -  ×  /    支持括号"),muted,220);
        label(9,114,ui_tr("回车计算  C 清零  退格删除"),muted,224);
    } else if (v.page==POMODORO || v.page==TIMERS) {
        label(9,27,v.location,teal,124);
        d.setTextColor(muted);d.drawRightString(v.hint?v.hint:"",230,27,font);
        d.setTextColor(white);d.drawCenterString(v.filename,120,49,&fonts::Font4);
        if (v.row_count==0) {
            d.fillRect(12,82,216,3,line);d.fillRect(12,82,216*v.progress/1000,3,teal);
        }
        if (v.page==POMODORO) {
            snprintf(s,sizeof s,ui_tr("%u 分  第 %u 轮"),v.row_total,v.row_selected+(!strcmp(v.location,ui_tr("专注"))));
            label(10,91,s,muted,119);d.setTextColor(v.clock_awake?teal:muted);
            d.drawRightString(v.clock_awake?ui_tr("Tab 常亮 开"):ui_tr("Tab 常亮 关"),230,91,font);
            label(10,114,ui_tr("回车开始/暂停   R 重置"),teal,222);
        } else if (v.row_count==2) {
            label(10,92,ui_tr("数字从右输入  退格删除"),muted,222);
            label(10,114,ui_tr("回车保存   Esc 取消"),teal,222);
        } else {
            label(10,91,v.row_count==1?ui_tr("Tab 倒计时"):ui_tr("Tab 秒表   D 设时"),muted,222);
            label(10,114,ui_tr("回车开始/暂停   R 重置"),teal,222);
        }
    } else if (v.page==DIGITAL_CLOCK) {
        clock_faces::face(d,v.clock,v.menu%3,tick,v.clock_awake,v.hint,ink,teal,white,muted);
    } else if (v.page==RECORDER) {
        d.fillCircle(13,34,4,v.recording?0xff655du:muted);
        label(24,25,v.recording?ui_tr("正在录音"):v.previewing?ui_tr("正在试听"):ui_tr("录音待机"),v.recording?teal:white,90);
        d.setTextColor(muted);d.drawRightString("WAV  16 kHz",232,26,&fonts::Font2);
        snprintf(s,sizeof s,"%02u:%02u",v.ms/60000,v.ms/1000%60);
        d.setTextColor(white);d.drawString(s,8,46,&fonts::Font4);
        const int bars=v.recording && v.meter[0]?std::min(15,1+(int)std::log2(v.meter[0])):0;
        for (int i=0;i<15;i++) d.fillRect(110+8*i,67-i,6,4+i,i<bars?teal:line);
        label(8,83,v.hint?v.hint:v.filename[0]?v.filename:"/Recordings",muted,224);
        label(8,113,v.recording?ui_tr("回车停止并保存"):v.previewing?ui_tr("回车停止试听"):ui_tr("回车录音  Tab 试听  L 列表"),teal,224);
    } else if (v.page==IR_REMOTE) {
        label(9,26,v.location,teal,222,scroll(v.location,222,tick));
        d.fillRoundRect(7,49,226,35,4,selection);
        label(16,57,v.filename,white,168,scroll(v.filename,168,tick));
        snprintf(s,sizeof s,"%u/%u",v.row_selected+1,v.row_total);
        d.setTextColor(muted);d.drawRightString(s,222,57,&fonts::Font2);
        label(8,89,v.hint?v.hint:v.progress==1?ui_tr("正在发射"):v.progress==3?ui_tr("红外发射失败"):v.rows[0][0]?v.rows[0]:v.progress==2?ui_tr("红外已发出"):ui_tr("左右换设备  上下选键"),muted,224);
        label(8,113,ui_tr("回车发射   Tab 码库"),teal,224);
    } else if (v.page==LEVEL) {
        const int cx=53,cy=68;
        d.drawCircle(cx,cy,36,line);d.drawCircle(cx,cy,13,muted);
        d.drawFastHLine(cx-35,cy,71,line);d.drawFastVLine(cx,cy-35,71,line);
        if (v.level_valid) {
            float dx=v.tilt_x*.20f,dy=-v.tilt_y*.20f;
            float length=std::hypot(dx,dy);if (length>30) {dx*=30/length;dy*=30/length;}
            d.fillCircle(cx+std::lround(dx),cy+std::lround(dy),5,teal);
            snprintf(s,sizeof s,"X  %+.1f°",v.tilt_x*.1);label(105,34,s,white,127);
            snprintf(s,sizeof s,"Y  %+.1f°",v.tilt_y*.1);label(105,57,s,white,127);
            label(105,80,v.level_relative?ui_tr("相对零点"):ui_tr("绝对倾角"),teal,127);
        } else label(97,58,ui_tr("等待读数"),muted,135);
        label(8,113,v.hint?v.hint:ui_tr("回车置零   R 复原"),muted,224);
    } else if (v.page==FILE_HOME || v.page==TRANSFER_MENU) {
        bool files=v.page==FILE_HOME;
        const char *items[]={files?"浏览存储卡":"USB 传输",files?"文件传输":"Wi-Fi 传输","自建热点"};
        const char *sub[]={files?"SD":"USB",files?"I/O":"LAN","AP"};
        for (unsigned i=0;i<(files?2u:3u);i++) {
            int y=files?31+i*35:24+i*29;
            if (v.menu==i) d.fillRect(6,y,228,30,selection);
            label(14,y+6,sub[i],teal,38);label(61,y+6,ui_tr(items[i]),white,150);label(215,y+6,">",teal,12);
        }
        label(9,115,v.hint?v.hint:ui_tr("回车打开   Esc 返回"),muted);
    } else if (v.page==LAN_TRANSFER) {
        if (v.row_total) {
            label(9,25,v.wifi_name,white,222);
            snprintf(s,sizeof s,ui_tr("密码  %s"),v.location);label(9,48,s,teal,222);
            snprintf(s,sizeof s,"http://%s",v.ip);label(9,76,s,white,222);
            label(9,113,v.hint?v.hint:ui_tr("Esc 关闭热点"),muted,222);
        } else {
        label(9,29,v.ip[0]?(v.sending?ui_tr("正在传输"):ui_tr("网页已就绪")):ui_tr("传输未启动"),teal);
        if (v.ip[0]) {
            label(9,52,ui_tr("同一 Wi-Fi 下用浏览器打开"),white);
            snprintf(s,sizeof s,"http://%s",v.ip);
            d.fillRect(6,75,228,24,selection);label(12,78,s,white);
        }
        if (v.ip[0] && v.sd_clock_khz && !v.hint) {
            snprintf(s,sizeof s,ui_tr("TF %u MHz   Esc 结束传输"),v.sd_clock_khz/1000);
            label(9,114,s,muted);
        } else label(9,114,v.hint?v.hint:ui_tr("Esc 结束传输"),muted);
        }
    } else if (v.page==TIME_SETTINGS) {
        label(10,26,v.clock[0]?v.clock:ui_tr("时间未设置"),teal);
        const char *actions[]={"手动设置时间","联网校时","开机自动校时"};
        for (unsigned i=0;i<3;i++) {
            int y=48+22*i;
            if (v.menu==i) d.fillRect(6,y-2,228,22,selection);
            label(13,y,ui_tr(actions[i]),white);
            if(i==2){
                d.setTextColor(v.auto_sync?teal:muted);
                d.drawRightString(ui_tr(v.auto_sync?"开启":"关闭"),226,y,font);
            }
        }
        label(8,114,v.hint?v.hint:ui_tr("上下选择   回车确认"),muted);
    } else if (v.page==TIME_EDIT) {
        label(9,29,ui_tr("年-月-日   时:分"),muted);
        int x=11;
        for (unsigned i=0;i<12;i++) {
            if (i==4 || i==6 || i==8 || i==10) {
                label(x,58,i==8?" ":i==10?":":"-",muted,10);x+=10;
            }
            char digit[2]={v.location[i],0};
            label(x,58,digit,i==v.row_selected?teal:white,12);
            if (i==v.row_selected) d.drawFastHLine(x,79,10,teal);
            x+=13;
        }
        label(8,91,v.hint?v.hint:ui_tr("输入数字   , / 移动"),muted);
        label(8,114,ui_tr("回车保存   Esc 取消"),muted);
    } else if (v.page==WIFI_SETTINGS) {
        label(9,28,v.net_status?v.net_status:ui_tr("未连接"),teal,224);
        label(9,50,v.wifi_name[0]?v.wifi_name:ui_tr("回车选择无线网络"),white,221,scroll(v.wifi_name,221,tick));
        if (v.clock[0]) label(9,77,v.clock,white);
        else label(9,77,v.online?ui_tr("网络时间  等待校时"):ui_tr("网络时间  --:--"),muted);
        label(9,114,v.hint?v.hint:ui_tr("回车选网   Esc 返回"),muted);
    } else if (v.page==WIFI_PASSWORD) {
        label(9,28,v.wifi_name,teal,222,scroll(v.wifi_name,222,tick));
        label(9,49,ui_tr("输入网络密码"),white);
        char mask[22];unsigned n=std::min(v.password_len,20u);memset(mask,'*',n);mask[n]='\0';
        d.fillRect(7,70,226,25,selection);label(13,74,mask,white,185);
        snprintf(s,sizeof s,"%u",v.password_len);d.setTextColor(muted);d.drawRightString(s,226,74,font);
        label(9,114,v.hint?v.hint:ui_tr("回车连接   Tab 取消"),muted);
    } else if (v.page==MUSIC_MENU) {
        static const char *const items[]={"正在播放","本地音乐","我的歌单","网络电台","最近播放"};
        for(unsigned i=0;i<5;i++){
            int y=23+19*i;
            bool focused=i==v.menu;
            if(focused){d.fillRoundRect(5,y,230,18,3,selection);d.fillRect(5,y+3,2,12,teal);}
            snprintf(s,sizeof s,"%u",i+1);
            label(15,y+1,s,teal,16);
            label(39,y+1,ui_tr(items[i]),focused?white:muted,171);
            const char *shortcuts[]={"","F","P","","R"};
            label(216,y+1,shortcuts[i],muted,14);
        }
        label(8,118,v.hint?v.hint:ui_tr("回车进入  Tab 回播放"),muted,224);
    } else if(v.page==RECENT){
        for(int tab=0;tab<2;tab++){
            int x=tab?122:5;
            bool focused=tab==(int)v.recent_radio;
            d.setTextColor(focused?teal:muted);
            d.drawCenterString(ui_tr(tab?"网络电台":"本地音乐"),x+56,24,font);
            if(focused)d.drawFastHLine(x+4,41,104,teal);
        }
        if(!v.row_count)label(14,67,ui_tr("暂无播放记录"),muted,220);
        for(unsigned i=0;i<v.row_count;i++){
            int y=44+i*18;
            bool focused=i==v.row_selected;
            if(focused)d.fillRoundRect(5,y,230,18,2,selection);
            snprintf(s,sizeof s,"%02u",(unsigned)v.selected/4*4+i+1);
            label(10,y+1,s,teal,20);
            label(34,y+1,v.rows[i],focused?white:muted,194,focused?scroll(v.rows[i],194,tick):0);
        }
        label(8,118,v.hint?v.hint:ui_tr("左右切换  回车播放"),muted,224);
    } else if (v.page==RADIO_STATIONS) {
        if(!v.row_count){
            const char *empty=v.radio_searching?"搜索中":v.query[0]?"没有匹配的电台":"暂无收藏";
            label(12,50,ui_tr(empty),white,215);
            if(!v.radio_searching)label(12,74,ui_tr(v.query[0]?"Esc 清空搜索":"在全部电台按 ] 收藏"),muted,218);
        }
        for(unsigned i=0;i<v.row_count;i++){
            int y=24+22*i;
            bool focused=i==v.row_selected;
            if(focused)d.fillRoundRect(5,y,230,21,3,selection);
            if(v.locked[i])d.fillTriangle(12,y+6,12,y+15,19,y+10,teal);
            if(v.radio_saved[i])station_star(224,y+10);
            label(25,y+2,v.rows[i],focused?white:muted,188,focused?scroll(v.rows[i],188,tick):0);
        }
        const char *help=v.radio_saved_only?"[ 全部  ] 移除  回车收听":"首字母搜  [ 收藏夹  ] 收藏";
        if(v.query[0] && !v.radio_saved_only)help="Esc 清空  ] 收藏  回车收听";
        label(8,115,v.hint?v.hint:ui_tr(help),v.hint?teal:muted,224);
    } else if (v.page==RADIO_PLAYER) {
        if(v.radio_saved[0])station_star(221,37);
        label(9,29,v.filename,white,200,scroll(v.filename,200,tick));
        if(v.location[0])label(9,53,v.location,teal,222,scroll(v.location,222,tick));
        if(v.hint)label(9,v.location[0]?78:54,v.hint,muted,151,scroll(v.hint,151,tick));
        if(v.kbps>0){snprintf(s,sizeof s,"%d kbps",v.kbps);d.setTextColor(teal);d.drawRightString(s,231,81,&fonts::Font2);}
        d.drawFastHLine(8,102,224,line);
        label(56,111,ui_tr("Esc 返回  ] 收藏"),muted,137);
        snprintf(s,sizeof s,"%u%%",v.volume);d.setTextColor(teal);d.drawRightString(s,232,112,&fonts::Font2);
    } else if (v.page==PLAYLIST_CONFIRM) {
        label(9,28,ui_tr(v.menu?"从歌单移除这首歌？":"删除这张歌单？"),white,224);
        d.fillRoundRect(6,53,228,28,3,selection);
        label(12,58,v.confirm_name,white,216,scroll(v.confirm_name,216,tick));
        label(9,89,ui_tr("音乐文件会保留"),muted);
        label(9,115,v.hint?v.hint:ui_tr("回车确认  Esc 取消"),teal,224);
    } else if (v.page==WIFI_LIST || v.page==PLAYLISTS || v.page==PLAYLIST_TRACKS || v.page==NOTES || v.page==FILE_LIST || v.page==RECORDING_LIST || v.page==IR_FILES || v.page==UPDATE_FILES || v.page==BOOK_SHELF) {
        bool wifi=v.page==WIFI_LIST;
        label(8,23,wifi?(v.scanning?ui_tr("正在扫描…"):ui_tr("选择无线网络")):v.location,teal,220);
        if (!v.row_count) label(10,54,wifi?(v.scanning?"":ui_tr("未找到网络")):v.page==PLAYLIST_TRACKS?ui_tr("在本地音乐按 ] 加歌"):v.page==BOOK_SHELF?ui_tr("将 TXT 放入 /Books"):v.page==UPDATE_FILES?ui_tr("目录中没有 BIN 文件"):v.page==IR_FILES?ui_tr("将 .ir 放入 /Remotes"):ui_tr("目录为空"),muted);
        for (unsigned i=0;i<v.row_count;i++) {
            int y=42+i*18;bool selected=i==v.row_selected;
            if (selected) d.fillRect(5,y,230,18,selection);
            const char *mark=wifi?(v.locked[i]?"*":"-"):v.folders[i]?"/":"·";
            label(12,y,mark,teal,14);
            label(31,y,v.rows[i],selected?white:muted,196,selected?scroll(v.rows[i],196,tick):0);
        }
        label(9,117,v.hint?v.hint:wifi?ui_tr("回车连接   R 重扫"):v.page==PLAYLISTS?ui_tr(v.action_selected?"回车新建  Esc 返回":v.menu?"N 新建   回车选择":"N 新建  R 改名  D 删除"):v.page==PLAYLIST_TRACKS?ui_tr(v.action_selected?"回车选歌  Esc 返回":"回车播放  A 添加  D 移除"):v.page==NOTES?ui_tr("N 新建  R 改名  回车编辑"):v.page==FILE_LIST?ui_tr("回车打开  D 删除  Esc 返回"):ui_tr("回车打开   Esc 上一级"),muted);
    } else if (v.page==NOTE_EDIT || v.page==NOTE_RENAME || v.page==PLAYLIST_NAME) {
        for(unsigned i=0;i<4;i++){
            if(v.name_selected && v.rows[i][0])
                d.fillRect(8,24+17*i,std::min(224,(int)d.textWidth(v.rows[i],font)),16,selection);
            label(8,24+17*i,v.rows[i],white,224);
        }
        int x=std::min(231,8+(int)v.progress*8);
        d.drawFastVLine(x,24+17*v.row_selected,15,teal);
        d.drawFastHLine(8,94,224,line);
        if(v.query[0]){
            label(8,96,v.query,teal,67);
            label(78,96,v.location[0]?v.location:ui_tr("无候选"),white,153);
            label(8,115,ui_tr("1~4 选字  [ ] 翻页"),muted,224);
        }else{
            label(8,96,v.hint?v.hint:v.menu?ui_tr("拼音输入"):ui_tr("英文输入"),teal,224);
            label(8,115,ui_tr((v.page==NOTE_RENAME || (v.page==PLAYLIST_NAME && v.renaming_list))?"Tab 切换  回车保存  Esc 取消":v.page==PLAYLIST_NAME?"Tab 切换  回车创建  Esc 取消":"Tab 切换  Esc 保存  Fn 左右"),muted,224);
        }
    } else if (v.page==FILE_DELETE) {
        label(9,28,v.progress?ui_tr("正在删除"):v.folders[0]?ui_tr("删除目录及全部内容？"):ui_tr("删除这个文件？"),white,224);
        d.fillRect(7,52,226,28,selection);
        label(12,57,v.confirm_name,white,216,scroll(v.confirm_name,216,tick));
        label(9,91,v.folders[0]?ui_tr("包含子目录和文件"):ui_tr("将从存储卡移除"),muted,222);
        label(9,115,v.progress?ui_tr("请保持存储卡插入"):v.hint?v.hint:ui_tr("回车删除   Esc 取消"),teal,224);
    } else if (v.page==UPDATE_SCREEN) {
        label(9,28,v.filename,white,223,scroll(v.filename,223,tick));
        if (v.location[0]) {snprintf(s,sizeof s,ui_tr("固件版本  %.32s"),v.location);label(9,53,s,teal);}
        if (v.menu==UPDATE_WRITING || v.menu==UPDATE_DONE) {
            d.fillRect(9,83,182,4,line);d.fillRect(9,83,182*v.progress/100,4,teal);
            snprintf(s,sizeof s,"%d%%",v.progress);d.setTextColor(white);d.drawRightString(s,231,76,font);
        } else label(9,80,ui_tr("Esc 返回选文件"),muted);
        label(9,113,v.hint?v.hint:"",white);
    } else if (v.page==BOOK_READER) {
        label(8,25,v.filename,teal,224,scroll(v.filename,224,tick));
        for (unsigned i=0;i<4;i++) label(8,45+i*17,v.rows[i],white,224);
        d.drawFastHLine(8,115,224,line);
        label(8,117,ui_tr("左右翻页"),muted,100);
        snprintf(s,sizeof s,"%d%%",v.progress);
        d.setTextColor(teal);d.drawRightString(s,231,117,font);
    } else if (v.page==FILE_INFO) {
        label(9,32,v.filename,white,220,scroll(v.filename,220,tick));
        snprintf(s,sizeof s,"%llu B",(unsigned long long)v.file_size);label(9,57,s,teal);
        label(9,81,v.location,muted,220,scroll(v.location,220,tick));
        label(9,115,ui_tr("D 删除   Esc 返回目录"),muted);
    } else if (v.page==SETTINGS) {
        const char *items[]={"播放音量","屏幕亮度","背光时间","按键音量","音频输出","Wi-Fi","强调色","固件更新","设备信息","时间","系统语言"};
        int top=std::clamp((int)v.menu-2,0,7);
        for (int i=top;i<top+4;i++) {
            int y=25+(i-top)*23;
            if (v.menu==(unsigned)i) d.fillRect(5,y,230,21,selection);
            label(13,y+2,ui_tr(items[i]),white,88);
            if (i==0 || i==1 || i==3) snprintf(s,sizeof s,"%u%%",i==0?v.volume:i==1?v.brightness:v.key_volume);
            else if (i==2 && v.timeout) snprintf(s,sizeof s,ui_tr("%u 秒"),v.timeout);
            else if (i==2) strcpy(s,ui_tr("常亮"));
            else snprintf(s,sizeof s,"%s",i==4?(v.remote?ui_tr("USB 线控"):v.usb?"USB DAC":ui_tr("机身音频")):i==5?(v.online?ui_tr("已连接"):">"):i==6?ui_tr(palettes[v.accent%4].name):i==10?(ui_english()?"English":ui_tr("简体中文")):">");
            d.setTextColor(teal); d.drawRightString(s,225,y+2,font);
        }
        label(9,117,v.menu==4?ui_tr("自动识别音频输出"):v.menu==6?ui_tr("左右换色   Esc 返回"):ui_tr("方向键调节  Esc 返回"),muted);
    } else if (v.page==DEVICE_INFO) {
        if (v.memory_info) {
            snprintf(s,sizeof s,ui_tr("可用 %u   最大块 %u KiB"),v.heap_free,v.heap_largest);label(8,28,s,white);
            if (!v.usb && (v.pcm_capacity_kib || !v.paused || v.radio_source))
                snprintf(s,sizeof s,ui_tr("最低 %u   PCM %u/%u KiB"),v.heap_low,(unsigned)v.pcm_kib,(unsigned)v.pcm_capacity_kib);
            else snprintf(s,sizeof s,ui_tr("最低可用 %u KiB"),v.heap_low);
            label(8,48,s,muted);
            snprintf(s,sizeof s,ui_tr("TF %u KiB   缓存 %u KiB"),v.swap_kib,v.swap_resident_kib);label(8,69,s,teal);
            snprintf(s,sizeof s,ui_tr("读入 %u   换出 %u 页"),v.swap_in,v.swap_out);label(8,90,s,white);
            label(8,115,v.location[0]?v.location:ui_tr("Tab 设备信息   Esc 返回"),muted,224);
        } else {
            snprintf(s,sizeof s,"Doudou OS   v%.32s",v.os_version?v.os_version:"--");
            label(8,24,s,teal,224);
            d.setTextColor(muted);d.drawString("Cardputer-Adv",8,44,&fonts::Font2);
            d.drawRightString("ESP32-S3 / 8MB",232,44,&fonts::Font2);
            if (v.sd_total) {
                const uint64_t used=v.sd_total-v.sd_free;
                const bool gib=v.sd_total>=(1ULL<<30);
                const double unit=gib?1073741824.0:1048576.0;
                snprintf(s,sizeof s,ui_tr("TF 已用 %.1f / %.1f %s"),used/unit,v.sd_total/unit,gib?"GiB":"MiB");
                label(8,65,s,white);
                d.fillRect(8,85,224,3,line);d.fillRect(8,85,224*used/v.sd_total,3,teal);
                snprintf(s,sizeof s,ui_tr("可用 %.2f %s"),v.sd_free/unit,gib?"GiB":"MiB");label(8,92,s,teal);
            } else label(8,73,v.card_reading?ui_tr("正在读取 TF 卡容量"):ui_tr("TF 卡容量不可用"),muted);
            label(8,115,ui_tr("Tab 内存用量   Esc 返回"),muted);
        }
    } else if (!v.count) {
        label(10,44,v.notice ? v.notice : ui_tr("暂无本地音乐"),white);
        label(10,76,ui_tr("音乐放入存储卡 /Music"),muted);
    } else if (v.page==LIBRARY || v.page==PLAYLIST_PICK) {
        snprintf(s,sizeof s,ui_tr("%s%s   %u 首"),v.query[0]?ui_tr("检索 "):ui_tr("键入首字母"),v.query,(unsigned)v.results);
        label(8,24,s,teal,v.page==PLAYLIST_PICK?153:224);
        if(v.page==PLAYLIST_PICK){
            snprintf(s,sizeof s,ui_tr("已选 %u"),v.row_total);
            d.setTextColor(teal);d.drawRightString(s,231,24,font);
        }
        if (!v.results) label(12,62,ui_tr("没有匹配歌曲"),muted);
        for (size_t row=0;row<v.visible_count;row++) {
            size_t n=v.visible[row]; int y=43+row*19;
            if (n==v.selected) d.fillRect(4,y,232,18,selection);
            if(v.page==PLAYLIST_PICK){
                d.drawRect(8,y+4,10,10,teal);
                if(v.locked[row]){d.drawLine(9,y+8,12,y+11,teal);d.drawLine(12,y+11,17,y+5,teal);}
            }else if (!v.radio_source && n==v.current) d.fillTriangle(10,y+4,10,y+13,17,y+8,teal);
            label(23,y,v.visible_names[row],n==v.selected?white:muted,208);
        }
        label(8,118,v.hint?v.hint:ui_tr(v.page==PLAYLIST_PICK?"回车加入  空格多选  Esc 返回":"回车播放  ] 加歌单  Tab 返回"),muted);
    } else if (v.page==LYRICS) {
        label(8,26,title,muted,224,scroll(title,224,tick));
        if (v.seek_direction) {
            snprintf(s,sizeof s,ui_tr("%s 10 秒   %02u:%02u"),v.seek_direction>0?ui_tr("快进"):ui_tr("快退"),v.ms/60000,v.ms/1000%60);
            label(8,70,s,teal,224);
        } else if (!lyrics.count) label(8,68,ui_tr("此曲暂无同步歌词"),white);
        else {
            label(8,51,lyrics.at(cue-1),muted,225);
            const char *active=lyrics.at(cue);
            label(8,75,active,teal,225,lyric_shift(v,active,225));
            label(8,100,lyrics.at(cue+1),muted,225);
        }
    } else {
        cover_tile(7,28);
        const unsigned steps[]={128,256,512,1024,2048,4096,8192,16384,24576,30000};
        for (int ch=0;ch<2;ch++) for (int j=0;j<10;j++)
            d.fillRect(7+33*ch+3*j,94,2,2,v.meter[ch]>=steps[j]?teal:line);
        label(80,28,title,white,153,scroll(title,153,tick));
        if (v.kbps) snprintf(s,sizeof s,"%s  %s%d kbps",ext,v.kbps<0?"~":"",std::abs(v.kbps));
        else snprintf(s,sizeof s,"%s  -- kbps",ext);
        label(80,51,s,muted,154);
        const char *caption=v.notice?v.notice:v.paused && !v.ms?ui_tr("回车或空格播放"):
                            cue>=0?lyrics.at(cue):lyrics.count?ui_tr("等待歌词"):ui_tr("暂无歌词");
        if (v.seek_direction) label(80,75,v.seek_direction>0?ui_tr("快进 10 秒"):ui_tr("快退 10 秒"),teal,154);
        else label(80,75,caption,teal,154,cue>=0 && !v.notice?lyric_shift(v,caption,154):scroll(caption,154,tick));
        unsigned total=v.total_ms?v.total_ms:metadata_ms;
        unsigned progress=total?std::min<uint64_t>(1000,(uint64_t)v.ms*1000/total):std::clamp(v.progress,0,1000);
        d.fillRect(8,100,224,3,line);
        d.fillRect(8,100,224*progress/1000,3,teal);
        char duration[18]="--:--";
        if (total) snprintf(duration,sizeof duration,"%02u:%02u",total/60000,total/1000%60);
        snprintf(s,sizeof s,"%02u:%02u / %s",v.ms/60000,v.ms/1000%60,duration);
        d.setTextColor(white);d.drawString(s,8,112,&fonts::Font2);
        label(108,111,v.mode_feedback && v.hint?v.hint:ui_tr("Tab 菜单"),v.mode_feedback?teal:muted,70);
        d.fillRect(180,117,3,5,teal);d.fillTriangle(182,117,188,113,188,125,teal);
        snprintf(s,sizeof s,"%u%%",v.volume);
        d.setTextColor(teal);d.drawRightString(s,232,112,&fonts::Font2);
    }
    if (v.timer_alert) {
        d.fillRect(4,108,232,24,selection);label(10,112,v.timer_alert,white,220);
    }
    if (v.volume_overlay || v.brightness_overlay) {
        unsigned value=v.brightness_overlay?v.brightness:v.volume;
        d.fillRoundRect(37,50,166,36,5,selection);
        snprintf(s,sizeof s,ui_tr(v.brightness_overlay?"亮度  %u%%":"音量  %u%%"),value);
        label(47,52,s,white,144);
        d.fillRect(47,75,146,4,line);
        d.fillRect(47,75,146*value/100,4,teal);
    }
    if (surface==&frame) frame.pushSprite(0,0);
}

static void allocate_screen(bool radio)
{
    cover.deleteSprite();
    frame.deleteSprite();
    frame.deletePalette();
    frame.setColorDepth(radio?2:8);frame.setPsram(false);
    surface=frame.createSprite(240,135) ? static_cast<lgfx::LovyanGFX*>(&frame) : &M5.Display;
    cover.setColorDepth(8); cover.setPsram(false);
    tile_ok=!radio && cover.createSprite(64,64)!=nullptr;
    has_cover=false;
}
static std::atomic<bool> asleep{false};
static std::atomic<unsigned> draws{0};
void ui_sleep(bool value){asleep.store(value);}
unsigned ui_draws(void){return draws.load();}

static void ui_task(void *)
{
    bool compact=false;
    allocate_screen(false);
    size_t previous=SIZE_MAX;unsigned generation=0;
    int battery=-1;
    unsigned last_read=0;
    for (;;) {
        PlayerView view;
        if (xQueueReceive(views,&view,portMAX_DELAY)!=pdTRUE) continue;
        if(asleep.load())continue;
        if(compact!=view.radio_source){
            compact=view.radio_source;
            allocate_screen(compact);
        }
        if (generation!=view.catalog_generation) {generation=view.catalog_generation;previous=SIZE_MAX;metadata_ms=0;}
        if (view.page==LAN_TRANSFER || view.radio_source) {
            if (previous!=SIZE_MAX) {lyrics.load(nullptr);previous=SIZE_MAX;}
        } else if ((view.page==NOW_PLAYING || view.page==LYRICS) && view.count && view.current!=previous) {
            metadata_ms=0;
            bool queued=true;
            if (!view.total_ms && media_worker_ready) {
                Timing t{};t.id=view.current;t.generation=generation;
                snprintf(t.path,sizeof t.path,"/sd/Music/%s",view.song);
                queued=xQueueSend(duration_requests,&t,0)==pdTRUE;
            }
            if(queued){change_track(view.song);previous=view.current;}
        }
        Timing t;
        if (xQueueReceive(duration_results,&t,0)==pdTRUE && view.count && t.id==view.current && t.generation==generation)
            metadata_ms=t.ms;
        unsigned tick=pdTICKS_TO_MS(xTaskGetTickCount());
        if (!last_read || tick-last_read>5000) {
            int reading=M5.Power.getBatteryLevel();
            battery=reading<0 ? -1 : std::min(100,reading);
            last_read=tick;
        }
        if(asleep.load())continue;
        display_view(view,battery,tick);
        ++draws;
    }
}
void ui_start()
{
    duration_requests=xQueueCreate(1,sizeof(Timing));
    duration_results=xQueueCreate(1,sizeof(Timing));
    configASSERT(duration_requests && duration_results);
    media_worker_ready=xTaskCreate(duration_task,"music_time",4096,nullptr,1,nullptr)==pdPASS;
    views=xQueueCreate(1,sizeof(PlayerView));
    configASSERT(views);
    xTaskCreatePinnedToCore(ui_task,"music_ui",12288,nullptr,2,nullptr,1);
}
void ui_update(const PlayerView *state) {xQueueOverwrite(views,state);}
