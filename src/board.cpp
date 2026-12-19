#include <M5Unified.h>
#include "volume_hold.h"
#include "utilities.h"
#include <atomic>
#include <cstring>
#include <cmath>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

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
static bool configured=false,feeder_attempted=false;
static unsigned last_volume=101;
static std::atomic<unsigned> target_volume{0};
static std::atomic<bool> spk_paused{false};
static std::atomic<bool> feeder_exit{false};
static std::atomic<bool> feeder_busy{false};
static std::atomic<uint32_t> stop_gen{0};
static StreamBufferHandle_t speaker_ring=nullptr;
static size_t ring_bytes;
static SemaphoreHandle_t feeder_wake=nullptr;
static SemaphoreHandle_t feeder_mutex=nullptr;
static SemaphoreHandle_t feeder_exited=nullptr;
static TaskHandle_t feeder_handle=nullptr;

static void apply_speaker_volume(unsigned volume)
{
    if (last_volume==volume) return;
    // Give sensitive earphones a wider quiet range. The M5 mixer squares
    // this control, so convert the desired amplitude into mixer units.
    float level=volume*0.01f;
    float amplitude=level*(0.12f+0.88f*level);
    float mixer=255.0f*std::sqrt(amplitude);
    // The ADV's mono mixer gain is 2*16*master^2*channel^2 / 2^36,
    // before the DAC trim. At master=200 keep channel <=231 to avoid
    // clipping full-scale music, preserving the curve through volume 80.
    if (mixer>207.0f) mixer=207.0f+(mixer-207.0f)*0.5f;
    M5.Speaker.setChannelVolume(0,std::lround(mixer));
    last_volume=volume;
}

static void speaker_feeder(void *)
{
    const size_t block_bytes=SPEAKER_BLOCK_FRAMES*sizeof(int16_t);
    const size_t prebuf_bytes=block_bytes*2;
    TickType_t prime_start=0;
    bool priming=false;
    for (;;) {
        if (feeder_exit.load(std::memory_order_acquire)) break;
        StreamBufferHandle_t ring=speaker_ring;
        if (!ring || spk_paused.load(std::memory_order_acquire)) {
            priming=false;
            xSemaphoreTake(feeder_wake,pdMS_TO_TICKS(20));
            continue;
        }
        size_t avail=xStreamBufferBytesAvailable(ring);
        if (avail<sizeof(int16_t)) {
            priming=false;
            xSemaphoreTake(feeder_wake,pdMS_TO_TICKS(20));
            continue;
        }
        if (M5.Speaker.isPlaying(0)>=2) {
            priming=false;
            vTaskDelay(pdMS_TO_TICKS(3));
            continue;
        }
        // Brief pre-buffer when starting from idle so track start/resume
        // never underruns immediately while the decoder runs ahead.
        if (!M5.Speaker.isPlaying(0) && avail<prebuf_bytes) {
            TickType_t now=xTaskGetTickCount();
            if (!priming) {priming=true;prime_start=now;}
            if (now-prime_start<pdMS_TO_TICKS(24)) {
                vTaskDelay(pdMS_TO_TICKS(2));
                continue;
            }
        }
        priming=false;
        uint32_t gen=stop_gen.load(std::memory_order_acquire);
        feeder_busy.store(true,std::memory_order_release);
        xSemaphoreTake(feeder_mutex,portMAX_DELAY);
        if (!feeder_exit.load(std::memory_order_acquire) &&
            !spk_paused.load(std::memory_order_acquire) &&
            stop_gen.load(std::memory_order_acquire)==gen &&
            speaker_ring==ring &&
            M5.Speaker.isPlaying(0)<2) {
            size_t got=xStreamBufferReceive(ring,speaker_blocks[slot],block_bytes,0);
            if (got>=sizeof(int16_t)) {
                apply_speaker_volume(target_volume.load(std::memory_order_relaxed));
                size_t frames=got/sizeof(int16_t);
                if (M5.Speaker.playRaw(speaker_blocks[slot],frames,48000,false,1,0))
                    slot=(slot+1)%3;
            }
        }
        xSemaphoreGive(feeder_mutex);
        feeder_busy.store(false,std::memory_order_release);
    }
    xSemaphoreGive(feeder_exited);
    vTaskDelete(NULL);
}

static void destroy_feeder()
{
    if (feeder_handle) {
        feeder_exit.store(true,std::memory_order_release);
        xSemaphoreGive(feeder_wake);
        // The ring and semaphores belong to the feeder until it acknowledges exit.
        xSemaphoreTake(feeder_exited,portMAX_DELAY);
        feeder_handle=nullptr;
    }
    if (speaker_ring) {vStreamBufferDelete(speaker_ring);speaker_ring=nullptr;}
    ring_bytes=0;
    if (feeder_wake) {vSemaphoreDelete(feeder_wake);feeder_wake=nullptr;}
    if (feeder_mutex) {vSemaphoreDelete(feeder_mutex);feeder_mutex=nullptr;}
    if (feeder_exited) {vSemaphoreDelete(feeder_exited);feeder_exited=nullptr;}
    feeder_exit.store(false,std::memory_order_release);
    feeder_busy.store(false,std::memory_order_release);
}

static void start_feeder()
{
    if (speaker_ring || feeder_handle) return;
    const unsigned caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    size_t available=heap_caps_get_free_size(caps);
    size_t largest=heap_caps_get_largest_free_block(caps);
    // Only the stream and its header must fit in one allocation. Budget
    // separately for the task, its locks and headroom for UI and TF reads.
    constexpr size_t overhead=8*1024;
    constexpr size_t minimum=2*SPEAKER_BLOCK_FRAMES*sizeof(int16_t);
    for (size_t bytes=32*1024;bytes>=minimum;bytes/=2) {
        if (available<2*bytes+overhead || largest<bytes+1+sizeof(StaticStreamBuffer_t)) continue;
        speaker_ring=xStreamBufferCreate(bytes,sizeof(int16_t));
        if (!speaker_ring) continue;
        feeder_wake=xSemaphoreCreateBinary();
        feeder_mutex=xSemaphoreCreateMutex();
        feeder_exited=xSemaphoreCreateBinary();
        if (feeder_wake && feeder_mutex && feeder_exited &&
            xTaskCreatePinnedToCore(speaker_feeder,"spk_feed",3072,nullptr,3,&feeder_handle,0)==pdPASS) {
            ring_bytes=bytes;
            ESP_LOGI("board_audio","speaker ring=%u bytes (~%u ms), free=%u largest=%u before allocation",
                     (unsigned)bytes,(unsigned)(bytes/96),(unsigned)available,(unsigned)largest);
            return;
        }
        feeder_handle=nullptr;
        destroy_feeder();
    }
    ESP_LOGW("board_audio","direct speaker mode, free=%u largest=%u",
             (unsigned)available,(unsigned)largest);
}

void speaker_release()
{
    destroy_feeder();
    M5.Speaker.end();
    configured=feeder_attempted=false;
    last_volume=101;
}
static bool configure_speaker()
{
    if (configured) return true;
    auto cfg=M5.Speaker.config();
    cfg.dma_buf_len=512;
    cfg.dma_buf_count=6;   // 64 ms I2S DMA buffer @ 48 kHz
    cfg.task_priority=4;
    cfg.task_pinned_core=0;
    M5.Speaker.config(cfg);
    if (!M5.Speaker.begin()) return false;
    // Apply the trim after begin(), which resets the ES8311 DAC gain to 0 dB.
    constexpr uint8_t trim=0xbf-20; // -10 dB, in 0.5 dB steps.
    uint8_t actual=0;
    bool confirmed=M5.In_I2C.writeRegister8(0x18,0x32,trim,100000)
        && M5.In_I2C.readRegister(0x18,0x32,&actual,1,100000) && actual==trim;
    M5.Speaker.setVolume(confirmed?200:112);
    ESP_LOGI("board_audio","DAC trim %s (register 0x%02x), dma=%ux%u prio=%u",
             confirmed?"confirmed":"using mixer fallback",actual,
             (unsigned)cfg.dma_buf_len,(unsigned)cfg.dma_buf_count,(unsigned)cfg.task_priority);
    configured=true;
    return true;
}
bool speaker_idle()
{
    if (speaker_ring && xStreamBufferBytesAvailable(speaker_ring)>0) return false;
    if (feeder_busy.load(std::memory_order_acquire)) return false;
    return !M5.Speaker.isPlaying(0);
}
bool speaker_writable()
{
    if (!configured || !speaker_ring) return M5.Speaker.isPlaying(0)<2;
    return xStreamBufferSpacesAvailable(speaker_ring)>=SPEAKER_BLOCK_FRAMES*sizeof(int16_t);
}
size_t speaker_buffered_frames()
{
    return speaker_ring ? xStreamBufferBytesAvailable(speaker_ring)/sizeof(int16_t) : 0;
}
size_t speaker_buffer_bytes() {return ring_bytes;}
void speaker_pause(bool paused)
{
    bool prev=spk_paused.exchange(paused,std::memory_order_acq_rel);
    if (prev==paused) return;
    if (paused) {
        if (feeder_mutex) xSemaphoreTake(feeder_mutex,portMAX_DELAY);
        M5.Speaker.stop(0);
        if (feeder_mutex) xSemaphoreGive(feeder_mutex);
    } else if (feeder_wake) {
        xSemaphoreGive(feeder_wake);
    }
}
bool speaker_play(int16_t *stereo, size_t frames, unsigned volume)
{
    if (frames>SPEAKER_BLOCK_FRAMES || !configure_speaker()) return false;
    // A key click may start I2S before track_open. Allocate only after
    // opening the decoder. A failed attempt can retry after a stop.
    if (!feeder_attempted) {
        feeder_attempted=true;
        start_feeder();
    }
    target_volume.store(volume,std::memory_order_relaxed);
    if (speaker_ring) {
        // The player is done with this block. Downmix in place before
        // copying to the ring, saving one permanent mono scratch buffer.
        for (size_t n=0;n<frames;n++)
            stereo[n]=((int32_t)stereo[2*n]+stereo[2*n+1])/2;
        size_t bytes=frames*sizeof(int16_t);
        size_t sent=xStreamBufferSend(speaker_ring,stereo,bytes,0);
        if (sent && feeder_wake) xSemaphoreGive(feeder_wake);
        return sent==bytes;
    }
    apply_speaker_volume(volume);
    for (size_t n=0;n<frames;n++)
        speaker_blocks[slot][n]=((int32_t)stereo[2*n]+stereo[2*n+1])/2;
    bool ok=M5.Speaker.playRaw(speaker_blocks[slot],frames,48000,false,1,0);
    if (ok) slot=(slot+1)%3;
    return ok;
}
void speaker_stop()
{
    if (feeder_mutex) xSemaphoreTake(feeder_mutex,portMAX_DELAY);
    stop_gen.fetch_add(1,std::memory_order_acq_rel);
    if (speaker_ring) xStreamBufferReset(speaker_ring);
    else feeder_attempted=false;
    M5.Speaker.stop(0);
    if (feeder_mutex) xSemaphoreGive(feeder_mutex);
}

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
