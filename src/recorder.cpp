#include <M5Unified.h>
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include <dirent.h>
#include <strings.h>
#include "utilities.h"
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
constexpr unsigned rate=16000, samples=512;
constexpr char folder[]="/sd/Recordings";
constexpr char legacy[]="/sd/Music/Recordings";
struct Capture {
    i2s_chan_handle_t rx;
    int16_t stereo[2*samples];
    unsigned peak[2],span[2],blocks;
    bool running;
};
Capture *capture;
FILE *file;
uint32_t bytes,peak;
TickType_t last_block;
unsigned sequence;
char filename[64],saved[64];

bool write_codec(uint8_t reg,uint8_t value) {
    return M5.In_I2C.writeRegister8(0x18,reg,value,100000);
}

bool start_adc() {
    M5.Mic.end();
    speaker_release();
    gpio_reset_pin(GPIO_NUM_41);
    gpio_reset_pin(GPIO_NUM_43);
    gpio_reset_pin(GPIO_NUM_46);
    i2s_chan_config_t channel=I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0,I2S_ROLE_MASTER);
    channel.dma_desc_num=8;channel.dma_frame_num=256;
    if (i2s_new_channel(&channel,nullptr,&capture->rx)!=ESP_OK) return false;
    i2s_std_config_t config={};
    config.clk_cfg=I2S_STD_CLK_DEFAULT_CONFIG(rate);
    config.slot_cfg=I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,I2S_SLOT_MODE_STEREO);
    config.gpio_cfg.mclk=GPIO_NUM_16;config.gpio_cfg.bclk=GPIO_NUM_41;
    config.gpio_cfg.ws=GPIO_NUM_43;config.gpio_cfg.dout=I2S_GPIO_UNUSED;config.gpio_cfg.din=GPIO_NUM_46;
    if (i2s_channel_init_std_mode(capture->rx,&config)!=ESP_OK || i2s_channel_enable(capture->rx)!=ESP_OK)
        return false;
    capture->running=true;
    vTaskDelay(pdMS_TO_TICKS(200));
    if (!write_codec(0x00,0x1f)) return false;
    vTaskDelay(pdMS_TO_TICKS(20));
    if (!write_codec(0x00,0x00)) return false;
    vTaskDelay(pdMS_TO_TICKS(20));
    // The ADV derives codec clocks from BCLK. Configure the ADC with BCLK running.
    const uint8_t setup[][2]={{0x01,0x30},{0x02,0},{0x03,0x10},{0x04,0x10},{0x05,0},
        {0x0b,0},{0x0c,0},{0x10,0x1f},{0x11,0x7f},{0x16,0x27},{0x00,0x80}};
    for (const auto &r:setup) if (!write_codec(r[0],r[1])) return false;
    vTaskDelay(pdMS_TO_TICKS(20));
    const uint8_t adc[][2]={{0x01,0xbf},{0x02,0x18},{0x06,3},{0x07,0},{0x08,0xff},
        {0x09,0x0c},{0x0a,0x0c},{0x32,0},{0x0d,1},{0x0e,2},{0x12,0},{0x13,0x10},
        {0x1b,0x0a},{0x1c,0x6a},{0x17,0xd7},{0x15,0},{0x14,0x1a},
        {0x37,0x48},{0x44,8},{0x45,0}};
    for (const auto &r:adc) if (!write_codec(r[0],r[1])) return false;
    vTaskDelay(pdMS_TO_TICKS(60));
    if (M5.In_I2C.readRegister8(0x18,0x17,100000)!=0xd7) return false;
    // Drop DMA frames produced during reset and analog startup before opening the recording timeline.
    for (unsigned i=0;i<channel.dma_desc_num;i++) {
        size_t got=0;
        esp_err_t err=i2s_channel_read(capture->rx,capture->stereo,sizeof capture->stereo,&got,0);
        if (err!=ESP_OK && err!=ESP_ERR_TIMEOUT) return false;
        if (got<sizeof capture->stereo) break;
    }
    return true;
}

void stop_adc() {
    if (capture->rx) {
        write_codec(0x0e,0x6a);write_codec(0x0d,0xfc);write_codec(0x00,0);
        if (capture->running) i2s_channel_disable(capture->rx);
        i2s_del_channel(capture->rx);
        gpio_reset_pin(GPIO_NUM_16);
    }
    free(capture);capture=nullptr;
}

bool checkpoint() {
    uint8_t h[44]={'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',
                   16,0,0,0,1,0,1,0,0,0,0,0,0,0,0,0,2,0,16,0,'d','a','t','a'};
    auto word=[&](unsigned pos,uint32_t v) { for (int i=0;i<4;i++) h[pos+i]=v>>(8*i); };
    word(4,36+bytes);word(24,rate);word(28,rate*2);word(40,bytes);
    return !fseek(file,0,SEEK_SET) && fwrite(h,1,sizeof h,file)==sizeof h &&
           !fflush(file) && !fsync(fileno(file)) && !fseek(file,0,SEEK_END);
}

bool open_file() {
    if (mkdir(folder,0775) && errno!=EEXIST) return false;
    for (unsigned i=0;i<99999;i++) {
        sequence=sequence%99999+1;
        snprintf(filename,sizeof filename,"%s/REC%05u.WAV",folder,sequence);
        int fd=open(filename,O_WRONLY|O_CREAT|O_EXCL,0664);
        if (fd<0) {if (errno==EEXIST) continue;return false;}
        file=fdopen(fd,"wb");
        if (!file) {close(fd);unlink(filename);return false;}
        return true;
    }
    return false;
}

bool save_samples(size_t frames) {
    if (bytes>INT32_MAX-44-frames*2) return false;
    unsigned peaks[2]={};
    int low[2]={INT16_MAX,INT16_MAX}, high[2]={INT16_MIN,INT16_MIN};
    for (size_t i=0;i<frames;i++) for (int ch=0;ch<2;ch++) {
        int value=capture->stereo[2*i+ch];
        low[ch]=std::min(low[ch],value);high[ch]=std::max(high[ch],value);
        peaks[ch]=std::max(peaks[ch],(unsigned)std::abs(value));
    }
    for (int ch=0;ch<2;ch++) {
        capture->peak[ch]=std::max(capture->peak[ch],peaks[ch]);
        capture->span[ch]=std::max(capture->span[ch],(unsigned)(high[ch]-low[ch]));
    }
    unsigned ch=(high[1]-low[1])>(high[0]-low[0]);
    peak=peaks[ch];
    for (size_t i=0;i<frames;i++) capture->stereo[i]=capture->stereo[2*i+ch];
    size_t n=fwrite(capture->stereo,sizeof(int16_t),frames,file);
    bytes+=n*2;
    return n==frames;
}
}

bool recorder_old_name(const char *s) {
    return strlen(s)==12 && !strncasecmp(s,"REC",3) && strspn(s+3,"0123456789")==5 && !strcasecmp(s+8,".wav");
}
void recorder_migrate() {
    DIR *d=opendir(legacy);
    if (!d) return;
    if (mkdir(folder,0775) && errno!=EEXIST) {closedir(d);return;}
    struct dirent *e;
    while ((e=readdir(d))) {
        if (e->d_type==DT_DIR || !recorder_old_name(e->d_name)) continue;
        char src[64],dest[64];
        snprintf(src,sizeof src,"%s/%.12s",legacy,e->d_name);
        snprintf(dest,sizeof dest,"%s/%.12s",folder,e->d_name);
        // FatFs also rejects overwrites. A collision keeps both originals intact.
        struct stat st;
        if (stat(dest,&st) && errno==ENOENT) rename(src,dest);
    }
    closedir(d);
}

bool recorder_active() {return file!=nullptr;}
void recorder_check_saved() {
    struct stat st;
    if (saved[0] && stat(saved,&st) && errno==ENOENT) saved[0]=0;
}
const char *recorder_saved() {return saved;}
const char *recorder_finish() {
    if (!file) return nullptr;
    bool ok=!ferror(file);
    ESP_LOGI("recorder","frames=%u peak_left=%u peak_right=%u",bytes/2,capture->peak[0],capture->peak[1]);
    bool silent=capture->span[0]<2 && capture->span[1]<2;
    stop_adc();
    clearerr(file);
    bool finalized=checkpoint();
    if (fclose(file)) finalized=false;
    file=nullptr;
    peak=0;
    if (!bytes) {unlink(filename); return "未录到音频";}
    if (!finalized) return "文件写入失败";
    strcpy(saved,filename);
    if (silent) return "未检测到麦克风信号";
    return ok?"录音已保存":"写入中断，已保存";
}

const char *recorder_start() {
    if (file) return nullptr;
    capture=static_cast<Capture*>(calloc(1,sizeof(Capture)));
    if (!capture) return "录音内存不足";
    if (!open_file()) {free(capture);capture=nullptr;return "无法创建录音文件";}
    bytes=peak=0;
    if (!checkpoint()) {recorder_finish();return "存储卡写入失败";}
    if (!start_adc()) {recorder_finish();return "麦克风启动失败";}
    last_block=xTaskGetTickCount();
    return nullptr;
}

const char *recorder_poll() {
    if (!file) return nullptr;
    size_t got=0;
    esp_err_t err=i2s_channel_read(capture->rx,capture->stereo,sizeof capture->stereo,&got,0);
    if (err!=ESP_OK && err!=ESP_ERR_TIMEOUT) {recorder_finish();return "麦克风采集中断";}
    if (got>=4) {
        last_block=xTaskGetTickCount();
        if (!save_samples(got/4)) {recorder_finish();return "存储卡写入中断";}
        if (++capture->blocks%128==0 && !checkpoint()) {recorder_finish();return "存储卡同步失败";}
    }
    if (xTaskGetTickCount()-last_block>pdMS_TO_TICKS(2200)) {recorder_finish();return "麦克风采集超时";}
    return nullptr;
}
void recorder_view(PlayerView *v) {
    v->recording=file!=nullptr;v->ms=(uint64_t)bytes*1000/(rate*2);
    v->meter[0]=peak;
    const char *leaf=strrchr(file?filename:saved,'/');
    if (leaf) snprintf(v->filename,sizeof v->filename,"%s",leaf+1);
}
