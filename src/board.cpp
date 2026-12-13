#include <M5Unified.h>
#include "volume_hold.h"
#include "utilities.h"
#include <cstring>
#include <cmath>
#include "esp_log.h"

void board_init()
{
    auto cfg = M5.config();
    cfg.fallback_board = m5::board_t::board_M5CardputerADV;
    cfg.internal_spk = true;
    M5.begin(cfg);
    M5.Display.setRotation(0);
    M5.Display.setBrightness(110);
    M5.Speaker.setVolume(100); // Quiet fallback until codec attenuation is confirmed.
    for (auto pair : {std::pair<int,int>{0x1d,0x7f},{0x1e,0xff},{0x1f,0},{1,1}})
        M5.In_I2C.writeRegister8(0x34,pair.first,pair.second,100000);
}

char read_key(bool volume_gestures,bool home_navigation)
{
    static VolumeHold hold;
    if (!volume_gestures) hold.key=0;
    uint32_t now=pdTICKS_TO_MS(xTaskGetTickCount());
    static char held_nav,held_light;
    static uint32_t light_repeat;
    static uint32_t repeat_at;
    if (!home_navigation) held_nav=0;
    M5.update();
    if (M5.BtnA.wasPressed()) return ' ';
    static const char map[4][15] = {"`1234567890-=\b","\tqwertyuiop[]\\",
                                    "  asdfghjkl;'\n","   zxcvbnm,./ "};
    static bool shift_down=false,fn_down=false;
    int n=M5.In_I2C.readRegister8(0x34,3,100000)&15;
    while(n--) {
        uint8_t key=M5.In_I2C.readRegister8(0x34,4,100000);
        if (!(key&127)) continue;
        int code=(key&127)-1, r=code/10, c=code%10;
        if (r>6 || c>7) continue;
        unsigned col=r*2+(c>=4), row=c%4;
        bool pressed=(key&128)!=0;
        if (row==2 && col==0) {fn_down=pressed;continue;}
        if (row==2 && col==1) {shift_down=pressed;continue;}
        char plain=map[row][col];
        if (plain=='-' || plain=='=') {
            if (plain==held_light) {
                if (!pressed) held_light=0;
                continue;
            }
            if (pressed && fn_down) {
                hold.key=0;
                held_light=plain;
                light_repeat=now+450;
                return plain=='-'?KEY_DIM:KEY_BRIGHTEN;
            }
        }
        if (volume_gestures && (plain=='-' || plain=='=')) {
            char event=volume_hold_event(&hold,plain,pressed,now);
            if (event) return event;
            continue;
        }
        if (home_navigation && (plain==',' || plain=='/')) {
            if (!pressed) {if (held_nav==plain) held_nav=0;continue;}
            if (held_nav==plain) continue;
            held_nav=plain;repeat_at=now+400;return plain;
        }
        if (!pressed) continue;
        if (fn_down && !volume_gestures && (plain==',' || plain=='/'))
            return plain==','?KEY_NOTE_LEFT:KEY_NOTE_RIGHT;
        static const char shifted[4][15]={"~!@#$%^&*()_+\b","\tQWERTYUIOP{}|",
                                          "  ASDFGHJKL:\"\n","   ZXCVBNM<>? "};
        if ((row==2 && col<2) || (row==3 && col<3)) continue;
        return shift_down?shifted[row][col]:map[row][col];
    }
    if (held_light && fn_down && (int32_t)(now-light_repeat)>=0) {
        light_repeat=now+170;
        return held_light=='-'?KEY_DIM:KEY_BRIGHTEN;
    }
    if (held_nav && (int32_t)(now-repeat_at)>=0) {repeat_at=now+155;return held_nav;}
    return volume_hold_poll(&hold,now);
}

static int16_t speaker_blocks[3][SPEAKER_BLOCK_FRAMES];
static int slot;
static bool configured=false;
static unsigned last_volume=101;
void speaker_release()
{
    M5.Speaker.end();
    configured=false;
    last_volume=101;
}
static bool configure_speaker()
{
    if (configured) return true;
    if (!M5.Speaker.begin()) return false;
    // Apply the trim after begin(), which resets the ES8311 DAC gain to 0 dB.
    constexpr uint8_t trim=0xbf-20; // -10 dB, in 0.5 dB steps.
    uint8_t actual=0;
    bool confirmed=M5.In_I2C.writeRegister8(0x18,0x32,trim,100000)
        && M5.In_I2C.readRegister(0x18,0x32,&actual,1,100000) && actual==trim;
    M5.Speaker.setVolume(confirmed?200:112);
    ESP_LOGI("board_audio","DAC trim %s (register 0x%02x)",confirmed?"confirmed":"using mixer fallback",actual);
    configured=true;
    return true;
}
bool speaker_idle() {return !M5.Speaker.isPlaying(0);}
bool speaker_writable() { return M5.Speaker.isPlaying(0)<2; }
bool speaker_play(const int16_t *stereo, size_t frames, unsigned volume)
{
    if (frames>SPEAKER_BLOCK_FRAMES || !configure_speaker()) return false;
    if (last_volume!=volume) {
        // Give sensitive earphones a wider quiet range. The M5 mixer squares
        // this control, so convert the desired amplitude into mixer units.
        float level=volume*0.01f;
        float amplitude=level*(0.12f+0.88f*level);
        M5.Speaker.setChannelVolume(0,std::lround(255.0f*std::sqrt(amplitude)));
        last_volume=volume;
    }
    for (size_t n=0;n<frames;n++)
        speaker_blocks[slot][n]=((int32_t)stereo[2*n]+stereo[2*n+1])/2;
    bool ok=M5.Speaker.playRaw(speaker_blocks[slot],frames,48000,false,1,0);
    if (ok) slot=(slot+1)%3;
    return ok;
}
void speaker_stop() { M5.Speaker.stop(0); }

void board_brightness(unsigned value) { M5.Display.setBrightness(255*value/100); }

void board_click(unsigned level)
{
    if (!level || !configure_speaker()) return;
    M5.Speaker.setChannelVolume(1,level);
    M5.Speaker.tone(1450,18,1,true);
}
#include "disk_screen.hpp"
static unsigned board_accent;
void board_set_accent(unsigned index) {board_accent=index%4;}
void board_disk_screen(const char *status,const char *hint)
{
    draw_disk_screen(M5.Display,status,hint,board_accent);
}

#include "boot.hpp"
void board_boot_animation()
{
    M5Canvas canvas(&M5.Display);
    canvas.setColorDepth(8);
    canvas.setPsram(false);
    if (!canvas.createSprite(240,135)) return;
    TickType_t deadline=xTaskGetTickCount();
    for (int i=0;i<29;i++) {
        draw_boot_frame(canvas,i,board_accent);
        canvas.pushSprite(0,0);
        if (read_key(false,false)) break;
        vTaskDelayUntil(&deadline,pdMS_TO_TICKS(36));
    }
}
