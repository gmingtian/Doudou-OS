#include "player.h"
#include "utilities.h"
#include "toolbox.h"
#include "locale_ui.h"
#include "notes.h"
#include "playlist.h"
#include <stdatomic.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "formats.h"
#include "storage.h"
#include "network.h"
#include "radio.h"
#include "recent.h"
#include <time.h>
#include "files.h"
#include "catalog.h"
#include "swap.h"
#include "ebook.h"
#include "update.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "driver/usb_serial_jtag.h"
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include "transfer.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "search.h"
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_vfs_fat.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"

#define MUSIC "/sd/Music"
static StreamBufferHandle_t pcm;
static char current_name[504];
static bool catalog_error, memory_info;
static size_t count, index_now;
static int board_volume=8, usb_volume=5;
static bool use_usb;
static int output_volume(void) {return use_usb?usb_volume:board_volume;}
static bool paused=true,history_pending;
typedef struct {RadioCatalog catalog;RadioStation tuned;unsigned index;
    bool save_error,paused_by_unplug,resume_requested;
    uint64_t feedback_until;
    const char *feedback;
} StationUi;
static char after_radio_key;
static void key_action(char k);
static StationUi *stations;
typedef enum {RADIO_OFF,RADIO_JOIN,RADIO_ON,RADIO_CLOSING,RADIO_WAIT,RADIO_FAILED} RadioState;
static RadioState radio_state,after_close;
static bool radio_idle(void){return radio_state==RADIO_OFF || radio_state==RADIO_FAILED;}
static unsigned radio_retries;
static uint64_t radio_retry_at,radio_stream_start;
static bool radio_chosen,local_was_paused;
static size_t local_after_radio=SIZE_MAX;
static uint64_t radio_frames,radio_last_data,radio_join_start;
static const char *radio_message;
static void radio_view(PlayerView *v);
static void radio_toggle(void);
static bool defer_local_song(size_t index);
static void open_library(unsigned parent,bool clear_search);
static void open_lists(bool add,size_t song);
static bool preview_playing,preview_eof;
static uint64_t preview_frames;
static char preview_name[120];
static const char *notice,*page_hint;
static unsigned page=HOME_SCREEN,menu,brightness=45, key_volume,timeout_index=2;
static const unsigned timeouts[]={0,15,30,60,120,300};
static nvs_handle_t settings;
static bool prefs_dirty;
enum {ORDERED,SHUFFLED,REPEAT_TRACK,MODE_COUNT};
static const char *const mode_names[]={"顺序","随机","单曲"};
static unsigned play_mode;
static SongList active_list,browsed_list;
static size_t queue_pos,list_cursor,add_song;
static bool adding_song,queue_ended,music_eof;
static uint64_t mode_hint_until,add_hint_until;
static unsigned list_parent,list_generation,music_choice,library_parent=NOW_PLAYING,confirm_parent;
static bool renaming_list,shelf_create,queue_detached;
static uint8_t *marked;
static size_t marked_count,prior_cursor,restore_cursor,list_preselect;
static char prior_query[24];
static Shuffle shuffle;

static unsigned accent,clock_style;
static bool clock_awake=true,pomo_awake,dark;
static bool auto_sync=true,boot_sync;
static TickType_t boot_sync_start;
static void cancel_boot_sync(void)
{
    if(boot_sync){boot_sync=false;network_enable(false);}
}
static void set_dark(bool asleep)
{
    dark=asleep;
    ui_sleep(asleep);
    board_brightness(asleep?0:brightness);
}
static uint64_t card_total,card_free;
static bool card_reading;
static portMUX_TYPE card_lock=portMUX_INITIALIZER_UNLOCKED;
static const unsigned home_targets[HOME_APPS]={MUSIC_MENU,FILE_HOME,BOOK_SHELF,SETTINGS,
    RECORDER,TOOLBOX,DIGITAL_CLOCK,NOTES};
static TickType_t last_input;
static unsigned tool_cursor,catalog_generation;
static bool erasing,music_edit,resume_after_erase;
static const char *timer_alert;
static uint64_t alert_until;
static uint64_t monotonic_ms(void) {return esp_timer_get_time()/1000;}

static void preferences(bool save)
{
    uint8_t fields[4]={(uint8_t)board_volume,(uint8_t)brightness,(uint8_t)key_volume,(uint8_t)timeout_index};
    if (save) {
        if (settings) {
            nvs_set_u8(settings,"accent",accent);
            nvs_set_u8(settings,"english",ui_english());
            nvs_set_u8(settings,"play_mode",play_mode);
            nvs_set_u8(settings,"clock_style",clock_style);
            nvs_set_u8(settings,"clock_awake",clock_awake);
            nvs_set_u8(settings,"pomo_awake",pomo_awake);
            nvs_set_u8(settings,"usb_volume",usb_volume);
        }
        if (settings && nvs_set_blob(settings,"display_audio",fields,sizeof fields)==ESP_OK) nvs_commit(settings);
        prefs_dirty=false;return;
    }
    size_t n=sizeof fields;
    if (nvs_flash_init()!=ESP_OK || nvs_open("music",NVS_READWRITE,&settings)!=ESP_OK) return;
    uint8_t color;
    if(nvs_get_u8(settings,"boot_sync",&color)==ESP_OK)auto_sync=color!=0;
    if(nvs_get_u8(settings,"play_mode",&color)==ESP_OK && color<MODE_COUNT) play_mode=color;
    if (nvs_get_u8(settings,"english",&color)==ESP_OK) ui_set_english(color==1);
    if (nvs_get_u8(settings,"pomo_awake",&color)==ESP_OK && color<=1) pomo_awake=color!=0;
    if (nvs_get_u8(settings,"clock_awake",&color)==ESP_OK && color<=1) clock_awake=color!=0;
    if (nvs_get_u8(settings,"clock_style",&color)==ESP_OK && color<3) clock_style=color;
    if (nvs_get_u8(settings,"accent",&color)==ESP_OK && color<4) accent=color;
    if (
        nvs_get_blob(settings,"display_audio",fields,&n)!=ESP_OK || n!=sizeof fields) return;
    if (fields[0]<=100) board_volume=fields[0];
    uint8_t saved;
    if (nvs_get_u8(settings,"usb_volume",&saved)==ESP_OK && saved<=100) usb_volume=saved;
    else if (board_volume<usb_volume) usb_volume=board_volume;
    if (fields[1]>=5 && fields[1]<=100) brightness=fields[1];
    if (fields[2]<=100) key_volume=fields[2];
    if (fields[3]<6) timeout_index=fields[3];
}
static size_t selected;
static uint64_t submitted;
static bool seeking;
static uint64_t seek_target;
static bool seek_pending,seek_save_pending;
static int seek_direction;
static TickType_t seek_changed;
static size_t saved_index=SIZE_MAX;
static uint32_t saved_seconds;
static unsigned peaks[2];
static bool last_ready;
static bool usb_host_started;
static int debug_fd=-1;
static char query[24];
static size_t result_count, cursor, search_next;
static TickType_t overlay_changed;
static enum {OVERLAY_NONE, OVERLAY_VOLUME, OVERLAY_LIGHT} overlay;

typedef struct {
    uint32_t tag,reason,seconds,heap,largest;
} PlaybackReset;
static RTC_NOINIT_ATTR volatile PlaybackReset checkpoint;
static PlaybackReset last_fault;
// Keep the existing playback record layout. An entry can fail before a decoder
// is loaded, so distinguish the directory operations from displaying the list.
enum { playback_tag=0x5a504c31, now_tag, library_tag, list_check_tag, list_read_tag,
       lists_tag, list_tracks_tag, sync_stop_tag };

static const char *music_stage(uint32_t tag)
{
    switch(tag) {
    case now_tag: return "正在播放";
    case library_tag: return "本地音乐";
    case list_check_tag: return "检查歌单";
    case list_read_tag: return "正在读取歌单";
    case lists_tag: return "我的歌单";
    case list_tracks_tag: return "歌单曲目";
    case sync_stop_tag: return "结束校时";
    default: return NULL;
    }
}

static const char *reset_label(unsigned reason)
{
    switch (reason) {
    case ESP_RST_PANIC: return "程序异常";
    case ESP_RST_TASK_WDT: case ESP_RST_INT_WDT: case ESP_RST_WDT: return "看门狗";
    case ESP_RST_BROWNOUT: case ESP_RST_PWR_GLITCH: return "供电异常";
    case ESP_RST_CPU_LOCKUP: return "CPU 锁死";
    default: return NULL;
    }
}

static void read_playback_reset(void)
{
    unsigned reason=esp_reset_reason();
    if ((checkpoint.tag==playback_tag || music_stage(checkpoint.tag)) && reset_label(reason)) {
        last_fault=checkpoint;
        last_fault.reason=reason;
        if (settings && nvs_set_blob(settings,"play_fault",&last_fault,sizeof last_fault)==ESP_OK)
            nvs_commit(settings);
    } else if (settings) {
        size_t size=sizeof last_fault;
        if (nvs_get_blob(settings,"play_fault",&last_fault,&size)!=ESP_OK || size!=sizeof last_fault)
            last_fault.tag=0;
    }
    checkpoint.tag=0;
    ESP_LOGI("player","boot reset=%u; last playback fault=%u at %us, heap=%u largest=%u",
             reason,(unsigned)last_fault.reason,(unsigned)last_fault.seconds,
             (unsigned)last_fault.heap,(unsigned)last_fault.largest);
}

static void mark_music(uint32_t tag)
{
    uint32_t seconds=(uint32_t)(submitted/48000);
    if (checkpoint.tag==tag && checkpoint.seconds==seconds) return;
    checkpoint.tag=0;
    checkpoint.seconds=seconds;
    checkpoint.heap=esp_get_free_heap_size();
    checkpoint.largest=heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    checkpoint.tag=tag;
}

static void sample_playback(void)
{
    if (page==PLAYLISTS) mark_music(lists_tag);
    else if (page==PLAYLIST_TRACKS) mark_music(list_tracks_tag);
    else if (page==LIBRARY) mark_music(library_tag);
    else if (!paused && track_loaded()) mark_music(playback_tag);
    else if (page==NOW_PLAYING) mark_music(now_tag);
    else checkpoint.tag=0;
}

static bool match_at(size_t i,size_t *song)
{
    if (i>=result_count) return false;
    if (!query[0]) {*song=i;return true;}
    return catalog_match_get(i,song);
}
static void filter(void)
{
    cursor=selected=search_next=result_count=0;
    if (!query[0]) {result_count=count;cursor=selected=index_now;search_next=count;}
}
static void search_step(void)
{
    if ((page!=LIBRARY && page!=PLAYLIST_PICK) || search_next>=count) return;
    char name[512];
    TickType_t start=xTaskGetTickCount();
    for(unsigned i=0;i<12 && search_next<count;i++) {
        size_t id=search_next++;
        if (!catalog_name(id,name,sizeof name)) {notice="曲库缓存读取失败";search_next=count;break;}
        if (title_matches(name,query)) {
            if (!catalog_match_set(result_count,id)) {notice="曲库缓存写入失败";search_next=count;break;}
            if (!result_count) selected=id;
            result_count++;
            if(restore_cursor && result_count==restore_cursor+1){
                cursor=restore_cursor;selected=id;restore_cursor=0;
            }
        }
        if (xTaskGetTickCount()-start>=pdMS_TO_TICKS(2)) break;
    }
}

static void scan(const char *folder, unsigned depth)
{
    char path[512];
    DIR *dir=opendir(folder);
    if (!dir) return;
    struct dirent *e;
    while (!catalog_error && (e=readdir(dir))) {
        if (e->d_name[0]=='.' || snprintf(path,sizeof path,"%s/%s",folder,e->d_name)>=(int)sizeof path) continue;
        if (!strcasecmp(folder,MUSIC "/Recordings") && recorder_old_name(e->d_name)) continue;
        if (e->d_type==DT_DIR) {
            if (depth<6) scan(path,depth+1);
            continue;
        }
        const char *ext=strrchr(e->d_name,'.');
        if (!ext || (strcasecmp(ext,".mp3") && !codec_supports(ext))) continue;
        if (!catalog_add(path+sizeof MUSIC)) {catalog_error=true;break;}
    }
    closedir(dir);
}

static uint64_t playback_position(void)
{
    if (seeking) return seek_target;
    size_t queued=use_usb?xStreamBufferBytesAvailable(pcm)/4:speaker_buffered_frames();
    return submitted>queued?submitted-queued:0;
}

typedef struct {
    uint32_t seconds;
    char name[sizeof current_name];
} ResumeRecord;

static void save_resume(bool force)
{
    static TickType_t failed_at;
    static bool retry;
    if (preview_playing || !settings || !track_loaded() || !current_name[0] || (seeking && !force)) return;
    TickType_t now=xTaskGetTickCount();
    if (retry && now-failed_at<pdMS_TO_TICKS(5000)) return;
    // Refill the audio buffers before writing flash. Repeated seeks only
    // need one resume record once the user settles on a position.
    if (seek_save_pending) {
        if (!force && now-seek_changed<pdMS_TO_TICKS(1000)) return;
        force=true;
        seek_save_pending=false;
    }
    uint32_t seconds=playback_position()/48000;
    if (index_now==saved_index && (seconds==saved_seconds ||
        (!force && seconds>saved_seconds && seconds-saved_seconds<120))) return;
    ResumeRecord record={.seconds=seconds};
    size_t bytes=strlen(current_name)+1;
    memcpy(record.name,current_name,bytes);
    esp_err_t err=nvs_set_blob(settings,"resume_v1",&record,offsetof(ResumeRecord,name)+bytes);
    if (err==ESP_OK) err=nvs_commit(settings);
    retry=err!=ESP_OK;
    if (retry) {failed_at=now;ESP_LOGW("player","resume save: %s",esp_err_to_name(err));return;}
    saved_index=index_now;saved_seconds=seconds;
}

static void restore_resume(void)
{
    ResumeRecord record;
    size_t bytes=sizeof record;
    if (!settings || nvs_get_blob(settings,"resume_v1",&record,&bytes)!=ESP_OK ||
        bytes<=offsetof(ResumeRecord,name)+1 || bytes>sizeof record ||
        strnlen(record.name,bytes-sizeof(record.seconds))!=bytes-sizeof(record.seconds)-1 ||
        record.seconds>UINT32_MAX/1000) return;
    size_t index;
    if (!catalog_find(record.name,&index) || !catalog_name(index,current_name,sizeof current_name)) return;
    index_now=saved_index=index;
    submitted=(uint64_t)record.seconds*48000;
    saved_seconds=record.seconds;
}

static void open_song(void)
{
    char path[520];
    queue_ended=music_eof=false;
    seeking=false;seek_pending=seek_save_pending=false;seek_direction=0;
    if (!catalog_name(index_now,current_name,sizeof current_name)) {
        track_close();current_name[0]=0;paused=true;notice="曲库缓存读取失败";return;
    }
    snprintf(path,sizeof path,"%s/%s",MUSIC,current_name);
    submitted=0;
    boot_sync=false;
    network_enable(false);
    if (!swap_compact()) ESP_LOGW("player","TF swap unavailable; keeping catalogue in RAM");
    ESP_LOGI("player","open %s; heap=%u largest=%u",current_name,
             (unsigned)esp_get_free_heap_size(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    bool opened=track_open(path);
    if (!opened && track_open_error()==TRACK_OPEN_MEMORY) {
        // Radio or the previous track can still own the optional output ring.
        // Release it once, and let the idle tasks reclaim deleted task stacks.
        ESP_LOGW("player","decoder memory low, releasing speaker and retrying");
        speaker_release();
        vTaskDelay(pdMS_TO_TICKS(5));
        opened=track_open(path);
    }
    if (opened) {notice=NULL;history_pending=true;}
    else {
        paused=true;
        notice=track_open_error()==TRACK_OPEN_MEMORY?"解码内存不足":
               track_open_error()==TRACK_OPEN_FILE?"曲目文件打开失败":"曲目格式不支持或损坏";
        ESP_LOGE("player","%s: %s, heap=%u largest=%u",notice,path,
                 (unsigned)esp_get_free_heap_size(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
    ESP_LOGI("player","decoder %s; volume=%d output=%s",track_loaded()?"open":"failed",output_volume(),use_usb?"usb":"board");
}

static void extra_view(PlayerView *v);
static bool recent_radio;
static unsigned recent_cursor;
static char recent_rows[4][97];

static void recent_rows_load(void)
{
    unsigned top=recent_cursor/4*4;
    RecentItem item;
    for(unsigned i=0;i<4 && top+i<recent_count(recent_radio);i++){
        const char *name="记录不可用";
        if(recent_get(recent_radio,top+i,&item)){
            if(recent_radio)name=item.name;
            else{
                char *slash=strrchr(item.source,'/');
                name=slash?slash+1:item.source;
                char *dot=strrchr(name,'.');
                if(dot)*dot=0;
            }
        }
        snprintf(recent_rows[i],sizeof recent_rows[i],"%.96s",name);
    }
}
static void begin_recent(bool radio)
{
    recent_radio=radio;recent_cursor=0;page=RECENT;page_hint=NULL;
    recent_rows_load();
}

static void ensure_track(void)
{
    if (track_loaded()) return;
    uint64_t position=submitted;
    open_song();
    if (track_loaded() && position) {
        seek_target=position;seek_pending=seeking=true;
        seek_changed=xTaskGetTickCount();notice="正在恢复进度";
    }
}

static void publish(void)
{
    // No album art, lyrics, directory reads or UI queue copies while dark.
    if(dark){peaks[0]=peaks[1]=0;return;}
    uint64_t audible=playback_position();
    PlayerView view={.count=count,.current=index_now,.selected=selected,
        .ms=audible/48,.total_ms=track_duration(),.menu=menu,.brightness=brightness,.key_volume=key_volume,.timeout=timeouts[timeout_index],.volume=output_volume(),.page=page,.progress=track_progress(),.kbps=track_kbps(),
        .paused=paused,.usb=use_usb,.remote=use_usb && dac_remote_online(),
        .notice=notice};
    for (int ch=0;ch<2;ch++) {
        view.meter[ch]=paused?0:peaks[ch];
        peaks[ch]=0;
    }
    memcpy(view.song,current_name,sizeof current_name);
    if (seeking || xTaskGetTickCount()-seek_changed<pdMS_TO_TICKS(1300)) view.seek_direction=seek_direction;
    memcpy(view.query,query,sizeof query);
    view.results=result_count;
    size_t top=cursor>1?cursor-1:0;
    if (result_count<=4) top=0;
    else if (top>result_count-4) top=result_count-4;
    if (page==LIBRARY || page==PLAYLIST_PICK) for (size_t i=top;i<result_count && view.visible_count<4;i++) {
        size_t id;char name[512];
        if (!match_at(i,&id) || !catalog_name(id,name,sizeof name)) break;
        size_t row=view.visible_count++;
        view.visible[row]=id;
        if(page==PLAYLIST_PICK && marked)view.locked[row]=(marked[id/8]>>(id%8))&1;
        const char *leaf=strrchr(name,'/');
        snprintf(view.visible_names[row],sizeof view.visible_names[row],"%.*s",96,leaf?leaf+1:name);
    }
    if(xTaskGetTickCount()-overlay_changed>=pdMS_TO_TICKS(950))overlay=OVERLAY_NONE;
    view.volume_overlay=overlay==OVERLAY_VOLUME;
    view.brightness_overlay=overlay==OVERLAY_LIGHT;
    view.wifi_enabled=network_enabled();
    extra_view(&view);radio_view(&view);
    view.play_mode=play_mode;view.mode_feedback=monotonic_ms()<mode_hint_until;
    view.hint=ui_tr(view.hint);view.notice=ui_tr(view.notice);
    view.net_status=ui_tr(view.net_status);view.timer_alert=ui_tr(view.timer_alert);
    ui_update(&view);
}

// Swap buffers only while the DAC is gated. Its callback shares the same
// lock as dac_set_buffer, so it no longer references the old ring on return.
static void size_usb_buffer(bool streaming)
{
    size_t capacity=streaming?6144:16384;
    if(pcm && xStreamBufferSpacesAvailable(pcm)==capacity)return;
    StreamBufferHandle_t replacement=xStreamBufferCreate(capacity,4);
    if(!replacement && !pcm)replacement=xStreamBufferCreate(4096,4);
    if(!replacement)return;
    dac_set_buffer(replacement);
    if(pcm)vStreamBufferDelete(pcm);
    pcm=replacement;
}

static void change_output(bool usb)
{
    speaker_stop();
    dac_gate(false);
    dac_discard();
    if (usb && !pcm) size_usb_buffer(!radio_idle());
    if (usb && (!pcm || !dac_ready())) usb=false;
    if (!usb && pcm) {
        dac_set_buffer(NULL);
        vStreamBufferDelete(pcm);
        pcm=NULL;
    }
    if (usb) dac_set_volume(usb_volume);
    use_usb=usb;
}

static void select_song(size_t index)
{
    if(defer_local_song(index))return;
    if (!track_loaded() && index==index_now && submitted) {ensure_track();return;}
    dac_discard();
    speaker_stop();
    index_now=index;
    open_song();
}

static size_t queue_size(void){return active_list.path[0]?active_list.count:count;}

static void reset_order(size_t pos)
{
    queue_pos=pos;queue_ended=false;
    shuffle_start(&shuffle,queue_size(),pos,esp_random());
}
static void remember_list(void)
{
    if(settings && nvs_set_str(settings,"playlist",queue_detached?"":active_list.path)==ESP_OK) nvs_commit(settings);
}
static void use_library(size_t song)
{
    if(active_list.path[0]){active_list.path[0]=0;queue_detached=false;remember_list();}
    reset_order(song);
}
static bool queue_song(size_t pos,size_t *song)
{
    if(active_list.path[0]) return list_track(&active_list,pos,song);
    *song=pos;return pos<count;
}
static void move_track(int direction,bool natural)
{
    size_t n=queue_size(),pos=queue_pos,song;
    if(!n)return;
    if(natural && ((play_mode==ORDERED && pos+1==n) ||
                   (play_mode==SHUFFLED && shuffle.rank+1==n))){
        queue_ended=true;paused=true;notice="队列播放完毕";return;
    }
    if(play_mode==SHUFFLED) pos=shuffle_step(&shuffle,n,direction);
    else if(!natural || play_mode!=REPEAT_TRACK) pos=(pos+(direction>0?1:n-1))%n;
    if(!queue_song(pos,&song)){paused=true;notice="歌单读取失败";return;}
    queue_pos=pos;
    if(natural){index_now=song;open_song();}
    else select_song(song);
}
static void toggle_music(void)
{
    if(radio_chosen){radio_toggle();return;}
    if(queue_ended){
        size_t n=queue_size(),song;
        if(!n)return;
        size_t start=play_mode==SHUFFLED?esp_random()%n:0;
        if(!queue_song(start,&song))return;
        reset_order(start);paused=false;select_song(song);return;
    }
    ensure_track();
    if(track_loaded()){paused=!paused;if(!use_usb)speaker_pause(paused);notice=NULL;}
}
static void restore_list(void)
{
    char path[PLAYLIST_PATH];size_t bytes=sizeof path;
    if(settings && saved_index!=SIZE_MAX && list_recover() && nvs_get_str(settings,"playlist",path,&bytes)==ESP_OK &&
       list_valid_path(path) && !list_begin(&active_list,path,SWAP_QUEUE_A)){
        const char *err=NULL;
        unsigned lines=0;
        while(list_scanning() && !err){
            err=list_scan_step(&active_list);
            if(++lines%64==0)vTaskDelay(1);
        }
        size_t id;
        if(!err)for(size_t pos=0;pos<active_list.count;pos++){
            if(list_track(&active_list,pos,&id) && id==index_now){reset_order(pos);return;}
        }
    }
    active_list.path[0]=0;reset_order(index_now);
}

static void seek_relative(bool forward)
{
    ensure_track();
    if (!track_loaded()) return;
    queue_ended=music_eof=false;
    const uint64_t step=10*48000;
    uint64_t base=playback_position();
    uint64_t target=forward?base+step:base>step?base-step:0;
    unsigned duration=track_duration();
    if (duration && target>(uint64_t)duration*48) target=(uint64_t)duration*48+47;
    dac_gate(false);speaker_stop();dac_discard();
    seek_target=target;seeking=true;seek_pending=true;
    seek_direction=forward?1:-1;seek_changed=xTaskGetTickCount();notice="正在定位…";
    publish();
}

static void finish_seek(void)
{
    seeking=false;
    notice=NULL;
    seek_changed=xTaskGetTickCount();
    seek_save_pending=true;
    publish();
}

// Extend the MP3 index or advance a sequential decoder in batches so the
// player can handle more key presses and cancellations between reads.
static void seek_step(void)
{
    if (seek_pending) {
        if ((seek_direction && xTaskGetTickCount()-seek_changed<pdMS_TO_TICKS(60)) ||
            !track_prepare_seek(seek_target)) {vTaskDelay(1);return;}
        seek_pending=false;
        if (track_seek(seek_target,&submitted)) {
            finish_seek();return;
        }
        if (seek_target<submitted) {
            int direction=seek_direction;
            open_song();
            if (!track_loaded()) return;
            seeking=true;seek_direction=direction;notice="正在定位…";
        }
        if (submitted==seek_target) {seeking=false;notice=NULL;return;}
    }
    uint64_t left=seek_target-submitted;
    int count=track_read(NULL,left>4096?4096:(size_t)left);
    if (count<=0) {
        seeking=false;
        if (count<0) {paused=true;notice="读取或解码失败";}
        else notice=paused?"已到曲末":NULL;
    } else {
        submitted+=count;
        if (submitted==seek_target) finish_seek();
    }
    vTaskDelay(1);
}

static NetworkState net;
static NetworkAP chosen;
static unsigned book_parent;
static unsigned ap_cursor;
static bool wait_for_lan, lan_active, sd_ok;
static bool wait_for_time,time_from_clock;
static TickType_t sync_start, clock_hint_until;
static bool keep_screen_lit(void)
{
    return (page==POMODORO && pomo_awake) ||
           (clock_awake && (page==DIGITAL_CLOCK || (time_from_clock && wait_for_time)));
}
static char time_digits[13];
static unsigned time_cursor;
static char password[65];

static void suspend_track(void)
{
    save_resume(true);
    submitted=playback_position();
    seeking=false;
    paused=true;speaker_stop();dac_gate(false);dac_discard();
    track_close();
}

static void stop_preview(const char *status)
{
    if (!preview_playing) return;
    preview_playing=preview_eof=false;
    speaker_stop();dac_gate(false);dac_discard();track_close();
    page_hint=status;
}

static void start_preview(const char *path)
{
    if (recorder_active() || !path || !*path) return;
    cancel_boot_sync();
    suspend_track();
    if (!track_open(path)) {page_hint="录音文件无法读取";return;}
    const char *leaf=strrchr(path,'/');
    snprintf(preview_name,sizeof preview_name,"%.119s",leaf?leaf+1:path);
    preview_frames=0;preview_eof=false;preview_playing=true;page_hint=NULL;
    page=RECORDER;
}

static void card_usage_task(void *arg)
{
    uint64_t total=0,free_bytes=0;
    if (esp_vfs_fat_info("/sd",&total,&free_bytes)!=ESP_OK || free_bytes>total)
        total=free_bytes=0;
    portENTER_CRITICAL(&card_lock);
    card_total=total;card_free=free_bytes;card_reading=false;
    portEXIT_CRITICAL(&card_lock);
    vTaskDelete(NULL);
}

static void read_card_usage(void)
{
    if (!sd_ok) return;
    portENTER_CRITICAL(&card_lock);
    bool busy=card_reading;
    card_reading=true;
    portEXIT_CRITICAL(&card_lock);
    if (!busy && xTaskCreate(card_usage_task,"card_usage",3072,NULL,1,NULL)!=pdPASS) {
        portENTER_CRITICAL(&card_lock);
        card_reading=false;
        portEXIT_CRITICAL(&card_lock);
    }
}

static bool prepare_network(void)
{
    boot_sync=false;
    suspend_track();
    speaker_release();
    bool ok=network_enable(true);
    network_read(&net);
    return ok;
}

static bool station_list(void)
{
    if(!stations){
        stations=calloc(1,sizeof *stations);
        if(!stations){page_hint=notice="内存不足";return false;}
        if(sd_ok)mkdir("/sd/Radio",0775);
        RadioCatalog *c=&stations->catalog;
        size_t n=0;
        esp_err_t e=settings?nvs_get_blob(settings,"radio_fav",NULL,&n):ESP_FAIL;
        if(e==ESP_OK && n){
            if(n%sizeof(uint64_t) || !(c->saved=malloc(n)) ||
               nvs_get_blob(settings,"radio_fav",c->saved,&n)!=ESP_OK)stations->save_error=true;
            else c->saved_count=n/sizeof(uint64_t);
        }else if(e!=ESP_OK && e!=ESP_ERR_NVS_NOT_FOUND)stations->save_error=true;
        radio_catalog_begin(c,0);
    }
    page=RADIO_STATIONS;page_hint=NULL;return true;
}
static void release_stations(void)
{
    if(stations){
        radio_catalog_close(&stations->catalog);
        free(stations->catalog.saved);
        free(stations);
    }
    stations=NULL;radio_chosen=false;radio_message=NULL;radio_state=RADIO_OFF;
}
static const char *save_station(RadioCatalog *c,uint64_t key)
{
    if(!key || stations->save_error || !settings)return "收藏保存失败";
    unsigned i=0,n=c->saved_count;
    while(i<n && c->saved[i]!=key)i++;
    bool remove=i<n;
    unsigned total=remove?n-1:n+1;
    size_t size=total*sizeof(uint64_t);
    uint64_t *updated=total?malloc(size):NULL;
    if(total && !updated)return "内存不足";
    if(i)memcpy(updated,c->saved,i*sizeof(uint64_t));
    if(!remove)updated[n]=key;
    else if(i+1<n)memcpy(updated+i,c->saved+i+1,(n-i-1)*sizeof(uint64_t));
    esp_err_t result=total?nvs_set_blob(settings,"radio_fav",updated,size):
                            nvs_erase_key(settings,"radio_fav");
    if(result!=ESP_OK || nvs_commit(settings)!=ESP_OK){free(updated);return "收藏保存失败";}
    free(c->saved);c->saved=updated;c->saved_count=total;
    radio_catalog_begin(c,remove?c->cursor:0);
    return remove?"已取消收藏":"已收藏";
}
static void station_home(void)
{
    page=HOME_SCREEN;menu=0;page_hint=NULL;
    if(radio_state==RADIO_OFF && !(stations && stations->paused_by_unplug))release_stations();
}
// Closing a stream and relinquishing Wi-Fi are separate operations. Only an
// pending automatic retries keep the network and decoder alive.
static void stop_station(unsigned dest,const char *message,RadioState next)
{
    radio_state=RADIO_CLOSING;
    radio_message=message;
    after_close=next;
    radio_http_cancel();
    speaker_stop();dac_gate(false);dac_discard();
    if(page!=dest || dest==RADIO_PLAYER || dest==RADIO_STATIONS)page_hint=NULL;
    page=dest;
    if(dest==HOME_SCREEN && !after_radio_key && !(stations && stations->paused_by_unplug))menu=0;
}
static void stop_radio_on_usb_loss(void)
{
    if(!stations || !radio_chosen)return;
    if(radio_state==RADIO_JOIN || radio_state==RADIO_ON || radio_state==RADIO_WAIT ||
       (radio_state==RADIO_CLOSING && after_close==RADIO_WAIT)){
        stations->paused_by_unplug=true;
        stations->resume_requested=false;
        stations->feedback_until=0;
        stop_station(radio_state==RADIO_JOIN?RADIO_PLAYER:page,"已暂停  空格继续",RADIO_OFF);
    }
}
static void stream_error(const char *message,bool retryable)
{
    if(retryable && radio_retries<2){
        radio_retries++;
        radio_retry_at=monotonic_ms()+radio_retries*900;
        stop_station(page,"正在重连电台",RADIO_WAIT);
    }else{
        stop_station(page,message,RADIO_FAILED);
    }
}
static void open_station_stream(void)
{
    network_transfer_power(true);
    ESP_LOGI("radio","opening station %u free=%u largest=%u",stations->index,
             (unsigned)esp_get_free_heap_size(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    if(!radio_http_start(stations->tuned.url,radio_retries>0)){
        stream_error("内存不足",false);return;
    }
    radio_state=RADIO_ON;
    radio_stream_start=radio_frames;
    radio_last_data=0;
    radio_message=NULL;
}
static void connect_station(unsigned destination)
{
    stations->paused_by_unplug=stations->resume_requested=false;
    radio_chosen=true;history_pending=true;
    radio_frames=radio_last_data=0;
    radio_retries=0;
    if(!radio_idle()){
        radio_retry_at=monotonic_ms();
        stop_station(destination,"正在切换",RADIO_WAIT);
        return;
    }
    suspend_track();
    speaker_release();
    (void)swap_compact();
    if(use_usb)size_usb_buffer(true);
    if(!radio_http_prepare(stations->tuned.url)){
        stop_station(RADIO_PLAYER,"内存不足",RADIO_OFF);return;
    }
    boot_sync=false; // The stream now owns Wi-Fi, including during retries.
    if(!network_start_radio()){
        stop_station(RADIO_PLAYER,"无线启动失败",RADIO_OFF);return;
    }
    network_read(&net);
    radio_state=RADIO_JOIN;radio_join_start=monotonic_ms();radio_message=NULL;
    page=WIFI_SETTINGS;page_hint="回车选网  Esc 取消";
}
static void tune_station(unsigned destination)
{
    if(!stations || radio_state==RADIO_CLOSING || !stations->catalog.count ||
       !stations->catalog.selected.url[0])return;
    stations->tuned=stations->catalog.selected;stations->index=stations->catalog.cursor;
    stations->catalog.playing_key=radio_key(stations->tuned.url);
    stations->catalog.playing_index=stations->index;
    connect_station(destination);
}
static void radio_toggle(void)
{
    if(!stations)return;
    if(radio_state==RADIO_CLOSING){
        if(stations->paused_by_unplug)stations->resume_requested=true;
        return;
    }
    if(radio_idle())connect_station(RADIO_PLAYER);
    else stop_station(radio_state==RADIO_JOIN?RADIO_PLAYER:page,"已停止  回车收听",RADIO_OFF);
}
static void step_station(int direction)
{
    if(!stations || radio_state==RADIO_CLOSING)return;
    RadioCatalog *c=&stations->catalog;
    unsigned n=c->count;
    if(!n || c->scan)return;
    unsigned next=c->playing_index<n?(c->playing_index+(direction>0?1:n-1))%n:
                                      (direction>0?0:n-1);
    radio_catalog_move(c,next);
    tune_station(page);
}
static bool defer_local_song(size_t index)
{
    if(!radio_chosen){if(stations)release_stations();return false;}
    if(radio_idle()){release_stations();return false;}
    local_after_radio=index;local_was_paused=paused;
    stop_station(NOW_PLAYING,NULL,RADIO_OFF);return true;
}
static void radio_tick(void)
{
    uint64_t now=monotonic_ms();
    if(radio_state==RADIO_ON){
        if(!net.online){
            radio_retry_at=now;
            stop_station(page,"等待 Wi-Fi 重连",RADIO_WAIT);
        }
        return;
    }
    if(radio_state==RADIO_JOIN || radio_state==RADIO_WAIT){
        bool joining=radio_state==RADIO_JOIN;
        if(!net.online){
            if(now-radio_join_start>(joining?90000:20000)){
                stop_station(joining?RADIO_PLAYER:page,"Wi-Fi 连接超时",RADIO_FAILED);
            }
            return;
        }
        if(!strncmp(stations->tuned.url,"https://",8) && time(NULL)<1577836800){
            if(joining)page_hint="等待网络校时";
            radio_message="等待网络校时";
            if(now-radio_join_start>30000)
                stop_station(joining?RADIO_PLAYER:page,"请先校准系统时间",RADIO_FAILED);
            return;
        }
        if(!joining && now<radio_retry_at)return;
        if(joining){
            memset(password,0,sizeof password);
            page=RADIO_PLAYER;page_hint=NULL;
        }
        open_station_stream();
        return;
    }
    if(radio_state!=RADIO_CLOSING || !radio_http_reap())return;
    radio_state=after_close;
    memset(password,0,sizeof password);
    if(radio_state==RADIO_WAIT){
        radio_join_start=now;
        return;
    }
    // The local decoder must not compete with the station's output queue.
    // Keep it only for the automatic retry / station switch above.
    network_transfer_power(false);
    radio_http_release();
    speaker_release();
    if(!network_enable(false))radio_message="无线关闭失败";
    if(use_usb)size_usb_buffer(false);
    network_read(&net);
    if(radio_state==RADIO_FAILED)return;
    if(after_radio_key){
        char key=after_radio_key;after_radio_key=0;
        release_stations();key_action(key);return;
    }
    if(local_after_radio!=SIZE_MAX){
        size_t next=local_after_radio;local_after_radio=SIZE_MAX;release_stations();
        paused=local_was_paused;select_song(next);
    }else if(stations && stations->paused_by_unplug){
        // Keep only the selected station and catalog while paused, even on Home.
        if(stations->resume_requested)connect_station(RADIO_PLAYER);
    }else if(page==HOME_SCREEN || (page>=FILE_HOME && page!=RADIO_PLAYER && page!=RADIO_STATIONS &&
             page!=MUSIC_MENU && page!=RECENT && page!=PLAYLISTS && page!=PLAYLIST_TRACKS && page!=PLAYLIST_PICK &&
             page!=PLAYLIST_NAME && page!=PLAYLIST_CONFIRM))release_stations();
}
static void radio_view(PlayerView *v)
{
    if(!stations)return;
    v->radio_source=radio_chosen;
    if(radio_chosen)v->paused=radio_state!=RADIO_ON || !radio_last_data;
    const RadioCatalog *c=&stations->catalog;
    const char *feedback=monotonic_ms()<stations->feedback_until?stations->feedback:NULL;
    if(page==RADIO_STATIONS){
        v->row_selected=c->cursor-c->top;v->row_total=c->count;
        v->radio_page=c->top/4+1;v->radio_saved_only=c->only_saved;
        v->radio_searching=c->scan!=NULL;
        memcpy(v->query,c->query,sizeof c->query);
        v->hint=feedback?feedback:stations->save_error?"收藏读取失败":NULL;
        for(unsigned i=c->top;i<c->count && v->row_count<4;i++){
            unsigned row=v->row_count++;
            snprintf(v->rows[row],sizeof v->rows[row],"%s",c->rows[row]);
            v->locked[row]=radio_state==RADIO_ON && c->row_keys[row]==c->playing_key;
            v->radio_saved[row]=radio_saved(c,c->row_keys[row]);
        }
    }else if(page==RADIO_PLAYER || (page==HOME_SCREEN && radio_chosen)){
        snprintf(v->filename,sizeof v->filename,"%s",stations->tuned.name);
        v->radio_saved[0]=radio_saved(c,c->playing_key);
        radio_http_title(v->location,sizeof v->location);
        v->kbps=radio_http_kbps();v->ms=radio_frames/48;
        if(page==RADIO_PLAYER && feedback)v->hint=feedback;
        else if(radio_state==RADIO_ON)
            v->hint=radio_last_data && monotonic_ms()-radio_last_data<600?"直播中":radio_http_status();
        else v->hint=radio_message?radio_message:radio_state==RADIO_CLOSING?"正在切换":"已停止  回车收听";
    }
}
static void radio_keys(char k)
{
    if(k=='\t'){
        music_choice=page==RADIO_PLAYER?0:3;page=MUSIC_MENU;page_hint=NULL;
        if(!radio_chosen)release_stations();
        return;
    }
    RadioCatalog *c=&stations->catalog;
    if(k==']'){
        uint64_t key=page==RADIO_PLAYER?c->playing_key:
            c->cursor<c->count?c->row_keys[c->cursor-c->top]:0;
        if(key){
            stations->feedback=save_station(c,key);
            stations->feedback_until=monotonic_ms()+1200;
        }
        return;
    }
    stations->feedback_until=0;
    if(page==RADIO_STATIONS){
        size_t len=strlen(c->query);
        if(k>='A' && k<='Z')k+='a'-'A';
        if(k=='['){
            c->only_saved=!c->only_saved;c->query[0]=0;
            radio_catalog_begin(c,0);
        }else if(k=='\b' || k=='`'){
            if(len){c->query[k=='`'?0:len-1]=0;radio_catalog_begin(c,0);}
            else if(c->only_saved){c->only_saved=false;radio_catalog_begin(c,0);}
            else {page=MUSIC_MENU;music_choice=3;page_hint=NULL;if(!radio_chosen)release_stations();}
        }else if((k>='a' && k<='z') || (k>='0' && k<='9')){
            if(len+1<sizeof c->query){c->query[len]=k;c->query[len+1]=0;radio_catalog_begin(c,0);}
        }else if(!c->count || c->cursor>=c->count)return;
        else if(k==';' || k=='.' || k==',' || k=='/'){
            if(c->scan)return;
            unsigned target;
            if(k==';' || k=='.')target=(c->cursor+(k=='.'?1:c->count-1))%c->count;
            else{
                unsigned pages=(c->count+3)/4;
                target=((c->top/4+(k=='/'?1:pages-1))%pages)*4+c->cursor%4;
                if(target>=c->count)target=c->count-1;
            }
            radio_catalog_move(c,target);
        }else if(k=='\n'){
            if(radio_state==RADIO_ON && c->row_keys[c->cursor-c->top]==c->playing_key)page=RADIO_PLAYER;
            else tune_station(RADIO_PLAYER);
        }
    }else if(k=='`' || k=='\b')station_list();
    else if(k==' ' && radio_state==RADIO_FAILED)stop_station(page,"已停止  回车收听",RADIO_OFF);
    else if(k=='\n' || k==' ')radio_toggle();
    else if(k==';' || k=='.')step_station(k=='.'?1:-1);
    else if(k=='f' || k=='F')open_library(MUSIC_MENU,true);
    else if(k=='p' || k=='P')open_lists(false,0);
}

static void finish_time_sync(const char *message)
{
    bool closed=network_enable(false);
    wait_for_time=false;
    page=time_from_clock?DIGITAL_CLOCK:TIME_SETTINGS;
    menu=time_from_clock?0:1;
    time_from_clock=false;
    if (page==DIGITAL_CLOCK && clock_awake && dark) {
        set_dark(false);
    }
    page_hint=closed?message:"无线关闭失败";
    clock_hint_until=xTaskGetTickCount()+pdMS_TO_TICKS(3500);
    ESP_LOGI("clock","sync finished: %s wifi=%d",page_hint,network_enabled());
}

static void start_time_sync(void)
{
    if(radio_chosen && !radio_idle()){
        page_hint=net.synced?"已完成网络校时":"电台联网校时中";
        if(time_from_clock)clock_hint_until=monotonic_ms()+2200;
        return;
    }
    if (!prepare_network()) {finish_time_sync("无线启动失败");return;}
    wait_for_time=true;sync_start=xTaskGetTickCount();
    page=WIFI_SETTINGS;page_hint="临时校时  回车选网";
}

static void open_lan(void)
{
    wait_for_lan=false;
    page=LAN_TRANSFER;
    if (!sd_ok || !transfer_start()) {page_hint=sd_ok?"网页启动失败":"请插入存储卡后重启";return;}
    lan_active=true;page_hint=NULL;
    if (!net.hotspot) network_transfer_power(true);
}

// Boot sync never enters a setup page or starts a scan. Network work runs
// in the existing Wi-Fi worker. Manual networking takes over its lifetime.
static void begin_boot_sync(bool offline_install)
{
    if(!auto_sync || offline_install || !network_has_saved() || network_enabled())return;
    boot_sync_start=xTaskGetTickCount();
    boot_sync=network_enable(true);
}
static void poll_boot_sync(void)
{
    if(!boot_sync)return;
    if(!network_enabled()){boot_sync=false;return;}
    TickType_t elapsed=xTaskGetTickCount()-boot_sync_start;
    if(!net.synced && elapsed<pdMS_TO_TICKS(net.online?20000:10000))return;
    bool synced=net.synced;
    bool closed=network_enable(false);
    boot_sync=false;
    network_read(&net);
    ESP_LOGI("clock","boot sync=%u wifi_closed=%u",synced,closed);
    if(page==TIME_SETTINGS)page_hint=!closed?"无线关闭失败":synced?"校时成功 已断网":"校时超时 已断网";
}

static void refresh_network(void)
{
    network_read(&net);
    poll_boot_sync();
    if (wait_for_time) {
        TickType_t elapsed=xTaskGetTickCount()-sync_start;
        if (net.online && net.synced) finish_time_sync("校时成功 已断网");
        else if (page==TIME_SETTINGS && elapsed>=pdMS_TO_TICKS(30000))
            finish_time_sync("校时超时 已断网");
        else if (page!=TIME_SETTINGS && elapsed>=pdMS_TO_TICKS(90000))
            finish_time_sync("连接超时 已断网");
        else if (net.online && page!=TIME_SETTINGS) {
            page=TIME_SETTINGS;menu=1;page_hint="正在校时  Esc 取消";sync_start=xTaskGetTickCount();
        }
    }
    if (page==DIGITAL_CLOCK && page_hint && (int32_t)(xTaskGetTickCount()-clock_hint_until)>=0)
        page_hint=NULL;
    if (lan_active && !net.online) {
        transfer_stop();lan_active=false;wait_for_lan=true;
        network_transfer_power(false);
        page=WIFI_SETTINGS;page_hint="网络已断开，请重新连接";
    }
    if (wait_for_lan && net.online) open_lan();
    if(page==WIFI_LIST && ap_cursor>=net.count)ap_cursor=0;
}

static void extra_view(PlayerView *v)
{
    v->catalog_generation=catalog_generation;
    v->accent=accent;
    v->os_version=esp_app_get_description()->version;
    uint64_t now_ms=monotonic_ms();
    if (now_ms<alert_until) v->timer_alert=timer_alert;
    v->sd_clock_khz=storage_clock_khz();
    if (page==DEVICE_INFO) {
        portENTER_CRITICAL(&card_lock);
        v->sd_total=card_total;v->sd_free=card_free;v->card_reading=card_reading;
        portEXIT_CRITICAL(&card_lock);
        unsigned caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
        v->heap_free=heap_caps_get_free_size(caps)/1024;
        v->heap_largest=heap_caps_get_largest_free_block(caps)/1024;
        v->heap_low=heap_caps_get_minimum_free_size(caps)/1024;
        if (!use_usb) {
            v->pcm_kib=speaker_buffered_frames()*sizeof(int16_t)/1024;
            v->pcm_capacity_kib=speaker_buffer_bytes()/1024;
        }
        SwapStats stats;swap_stats(&stats);v->memory_info=memory_info;
        v->swap_in=stats.reads;v->swap_out=stats.writes;v->swap_kib=stats.disk_kib;
        v->swap_resident_kib=stats.resident_kib;
        const char *stage=music_stage(last_fault.tag);
        if (stage && reset_label(last_fault.reason))
            snprintf(v->location,sizeof v->location,ui_tr("上次%s  %s"),ui_tr(reset_label(last_fault.reason)),ui_tr(stage));
        else if (last_fault.tag==playback_tag && reset_label(last_fault.reason))
            snprintf(v->location,sizeof v->location,ui_tr("上次%s  %u:%02u"),ui_tr(reset_label(last_fault.reason)),
                     (unsigned)last_fault.seconds/60,(unsigned)last_fault.seconds%60);
    }
    v->online=net.online;v->joining=net.joining;v->scanning=net.scanning;v->synced=net.synced;
    v->net_status=net.status;v->sending=transfer_busy();v->hint=page_hint;
    network_clock(v->clock,sizeof v->clock,page!=HOME_SCREEN);
    if (page==RECORDER) {
        recorder_view(v);
        if (preview_playing) {
            v->previewing=true;v->ms=preview_frames/48;
            snprintf(v->filename,sizeof v->filename,"%s",preview_name);
        }
    }
    if (page==FILE_DELETE) {
        const FileEntry *entry=files_selected();
        if (entry) {
            snprintf(v->confirm_name,sizeof v->confirm_name,"%s",entry->name);
            v->folders[0]=entry->folder;
        }
        v->progress=erasing;
    }
    if (page==POMODORO) v->clock_awake=pomo_awake;
    if (page==LAN_TRANSFER && net.hotspot && lan_active) {
        v->row_total=1;
        snprintf(v->location,sizeof v->location,"%s",net.ap_password);
    }
    if (page==NOW_PLAYING) {
        v->hint=ui_tr(mode_names[play_mode]);
        if(queue_detached)snprintf(v->location,sizeof v->location,"%s",ui_tr("当前队列"));
        else if(active_list.path[0]){
            const char *name=strrchr(active_list.path,'/')+1;
            snprintf(v->location,sizeof v->location,"%.*s",(int)strlen(name)-5,name);
        }
    }
    if (page==NOTE_EDIT || page==NOTE_RENAME || page==PLAYLIST_NAME) {
        note_view(v);
        if(page_hint)v->hint=page_hint;
    }
    if(page==MUSIC_MENU)v->menu=music_choice;
    if(page==RECENT){
        v->recent_radio=recent_radio;
        v->row_total=recent_count(recent_radio);
        v->row_selected=recent_cursor%4;
        v->selected=recent_cursor;
        v->row_count=v->row_total-recent_cursor/4*4;
        if(v->row_count>4)v->row_count=4;
        memcpy(v->rows,recent_rows,sizeof recent_rows);
    }
    if(page==PLAYLIST_PICK)v->row_total=marked_count;
    if(page==PLAYLIST_NAME)v->renaming_list=renaming_list;
    if(page==PLAYLIST_CONFIRM){
        v->menu=confirm_parent==PLAYLIST_TRACKS;
        if(v->menu){
            size_t id;char path[512];
            if(list_cursor && list_track(&browsed_list,list_cursor-1,&id) && catalog_name(id,path,sizeof path)){
                const char *slash=strrchr(path,'/');
                snprintf(v->confirm_name,sizeof v->confirm_name,"%.255s",slash?slash+1:path);
            }
        }else if(files_selected()){
            const char *name=files_selected()->name;
            snprintf(v->confirm_name,sizeof v->confirm_name,"%.*s",(int)strlen(name)-5,name);
        }
    }
    if (page==PLAYLIST_TRACKS) {
        const char *leaf=strrchr(browsed_list.path,'/')+1;
        snprintf(v->location,sizeof v->location,"%.*s",(int)strlen(leaf)-5,leaf);
        size_t top=list_cursor>2?list_cursor-2:0;
        v->action_selected=list_cursor==0;v->row_total=browsed_list.count+1;v->row_selected=list_cursor-top;
        static size_t cached_top=SIZE_MAX,cached_count;
        static unsigned cached_region;
        static char rows[4][97];
        // Invalidate when a new file opens, even when its length matches the previous one.
        static unsigned generation;
        if(generation!=list_generation || top!=cached_top || cached_count!=browsed_list.count || cached_region!=browsed_list.region){
            cached_top=top;cached_count=browsed_list.count;cached_region=browsed_list.region;generation=list_generation;
            memset(rows,0,sizeof rows);
            for(size_t i=0;i<4 && top+i<v->row_total;i++){
                if(top+i==0)continue;
                size_t id;char name[512];
                if(list_track(&browsed_list,top+i-1,&id) && catalog_name(id,name,sizeof name)){
                    const char *slash=strrchr(name,'/');
                    snprintf(rows[i],sizeof rows[i],"%.*s",96,slash?slash+1:name);
                }
            }
        }
        v->row_count=v->row_total-top>4?4:v->row_total-top;
        memcpy(v->rows,rows,sizeof rows);
        if(!top)snprintf(v->rows[0],sizeof v->rows[0],"%s",ui_tr("+ 添加歌曲"));
        if(list_scanning())v->hint="正在读取歌单";
    }
    if (page==TOOLBOX) v->menu=tool_cursor;
    if (page==CALCULATOR || page==TIMERS || page==POMODORO) tool_view(v,now_ms);
    if (page==IR_REMOTE) remote_view(v);
    if (page==LEVEL) level_view(v);
    if (page==DIGITAL_CLOCK) {v->menu=clock_style;v->clock_awake=clock_awake;}
    if(page==TIME_SETTINGS){v->auto_sync=auto_sync;if(boot_sync && !v->hint)v->hint="开机校时中";}
    if (page==TIME_EDIT) {
        memcpy(v->location,time_digits,sizeof time_digits);
        v->row_selected=time_cursor;
    }
    snprintf(v->ip,sizeof v->ip,"%s",lan_active?net.ip:"");
    snprintf(v->wifi_name,sizeof v->wifi_name,"%s",page==WIFI_PASSWORD?chosen.ssid:net.ssid);
    if (page==WIFI_PASSWORD) v->password_len=strlen(password);
    if (page==WIFI_LIST) {
        unsigned top=ap_cursor>1?ap_cursor-1:0;
        v->row_selected=ap_cursor-top;v->row_total=net.count;
        for (unsigned i=top;i<net.count && v->row_count<4;i++) {
            unsigned r=v->row_count++;
            snprintf(v->rows[r],sizeof v->rows[r],"%s",net.aps[i].ssid);
            v->locked[r]=net.aps[i].secured;
        }
    } else if (page==FILE_LIST || page==PLAYLISTS || page==NOTES || page==RECORDING_LIST || page==IR_FILES || page==UPDATE_FILES || page==BOOK_SHELF || page==FILE_INFO) {
        const FileBrowser *f=files_view();
        snprintf(v->location,sizeof v->location,"%s",f->path[3]?f->path+3:"/");
        v->row_selected=f->cursor-f->top;v->row_total=f->total;
        for (unsigned i=f->top;i<f->total && v->row_count<4;i++) {
            unsigned r=v->row_count++;
            snprintf(v->rows[r],sizeof v->rows[r],"%.*s",96,f->rows[r].name);
            v->folders[r]=f->rows[r].folder;
        }
        const FileEntry *entry=files_selected();
        if (entry) {
            snprintf(v->filename,sizeof v->filename,"%.*s",119,entry->name);
            v->file_size=entry->bytes;
        }
        if(page==PLAYLISTS){
            if(adding_song){
                char name[512];
                if(catalog_name(add_song,name,sizeof name)){
                    const char *leaf=strrchr(name,'/');
                    snprintf(v->location,sizeof v->location,"%.119s",leaf?leaf+1:name);
                }
            }else snprintf(v->location,sizeof v->location,ui_tr("%u 张歌单"),f->total);
            v->menu=adding_song;v->action_selected=shelf_create;
            for(unsigned i=0;i<v->row_count;i++){
                char *ext=strrchr(v->rows[i],'.');if(ext && !strcasecmp(ext,".m3u8"))*ext=0;
            }
        }
        if(page==PLAYLISTS && !f->top){
            unsigned keep=v->row_count<3?v->row_count:3;
            memmove(v->rows+1,v->rows,keep*sizeof v->rows[0]);
            snprintf(v->rows[0],sizeof v->rows[0],"%s",ui_tr("+ 新建歌单"));
            v->row_count=keep+1;v->row_selected=shelf_create?0:f->cursor+1;
        }
        if (!f->accessible) v->hint="存储卡读取失败";
    } else if (page==UPDATE_SCREEN) {
        UpdateStatus u;update_status(&u);v->menu=u.state;v->progress=u.percent;
        snprintf(v->filename,sizeof v->filename,"%s",u.name);
        snprintf(v->location,sizeof v->location,"%s",u.version);v->hint=u.message;
    } else if (page==BOOK_READER) {
        const BookPage *b=book_page();
        snprintf(v->filename,sizeof v->filename,"%.*s",119,b->title);
        memcpy(v->rows[0],b->lines[0],96);
        for(unsigned i=1;i<BOOK_LINES;i++) memcpy(v->rows[i],b->lines[i],96);
        v->progress=b->percent;
    }
}

static void select_network(void)
{
    if (!network_join(&chosen,password)) {page_hint="网络忙，请重试";return;}
    memset(password,0,sizeof password);
    page=WIFI_SETTINGS;page_hint=NULL;
}

static void exit_wireless(void)
{
    if (transfer_busy()) {page_hint="请等待当前传输完成";return;}
    transfer_stop();lan_active=false;wait_for_lan=false;
    unsigned previous=net.hotspot?2:1;
    if (!net.hotspot) network_transfer_power(false);
    if (!network_enable(false)) {page_hint="无线关闭失败";return;}
    if (transfer_changed()) {preferences(true);esp_restart();}
    page=TRANSFER_MENU;menu=previous;page_hint=NULL;
}

static void erase_start(void)
{
    char path[512];
    if (!files_path(path,sizeof path)) {page_hint="文件路径过长";return;}
    music_edit=!strcasecmp(path,MUSIC) || !strncasecmp(path,MUSIC "/",sizeof MUSIC);
    resume_after_erase=music_edit && !paused;
    if (music_edit && track_loaded()) suspend_track();
    int err=files_delete_start(path);
    erasing=!err;
    if (err) {
        page=FILE_LIST;page_hint=err==ENOMEM?"删除所需内存不足":"无法开始删除";
        if (resume_after_erase) {ensure_track();paused=!track_loaded();}
    }
}

static void erase_poll(void)
{
    int err;bool changed;
    if (!erasing || !files_delete_result(&err,&changed)) return;
    erasing=false;
    if (changed && music_edit) {
        catalog_reset();catalog_error=false;scan(MUSIC,0);
        count=catalog_count();
        if (catalog_error || (count && !catalog_sort())) {count=0;notice="曲库缓存读取失败";}
        bool retained=count && catalog_find(current_name,&index_now);
        if (!retained) {
            index_now=0;submitted=0;current_name[0]=0;resume_after_erase=false;
            if (count) catalog_name(0,current_name,sizeof current_name);
        }
        use_library(index_now);saved_index=SIZE_MAX;filter();++catalog_generation;
    }
    if (resume_after_erase) {ensure_track();paused=!track_loaded();}
    if (changed) recorder_check_saved();
    files_refresh();page=FILE_LIST;
    page_hint=!err?"已删除":changed?"部分已删除，请检查目录":err==EACCES?"文件受保护或正在使用":
              err==ENOMEM?"删除所需内存不足":"删除失败，请检查存储卡";
}
static void open_library(unsigned parent,bool clear_search)
{
    library_parent=parent;
    page=LIBRARY;page_hint=NULL;
    if(clear_search){query[0]=0;filter();}
    else if(result_count)match_at(cursor,&selected);
}

static void open_lists(bool add,size_t song)
{
    mark_music(list_check_tag);
    if(!sd_ok || (mkdir(PLAYLIST_ROOT,0775) && errno!=EEXIST) || !list_recover()){
        page_hint=notice="存储卡读取失败";return;
    }
    list_parent=page;adding_song=add;add_song=song;page=PLAYLISTS;page_hint=NULL;
    mark_music(list_read_tag);
    files_open_root(FILES_PLAYLISTS);
    if(active_list.path[0] && !queue_detached)files_focus(strrchr(active_list.path,'/')+1);
    shelf_create=!files_view()->total;
}

static void browse_list(const char *path,size_t preferred)
{
    unsigned region=active_list.region==SWAP_QUEUE_A?SWAP_QUEUE_B:SWAP_QUEUE_A;
    page_hint=list_begin(&browsed_list,path,region);
    if(page_hint){page=PLAYLISTS;return;}
    list_cursor=0;list_preselect=preferred;++list_generation;page=PLAYLIST_TRACKS;
}

enum ListOperation {LIST_IDLE,ADD_ONE,ADD_MARKED,REMOVE_TRACK};
static enum ListOperation operation;
static atomic_bool edit_done;
static char edit_path[PLAYLIST_PATH];
static const char *edit_error;
static size_t added_count;

static void list_worker(void *arg)
{
    if(operation==ADD_ONE)edit_error=list_append(edit_path,add_song);
    else if(operation==REMOVE_TRACK)edit_error=list_remove(&browsed_list,list_cursor-1);
    else edit_error=list_add_selected(browsed_list.path,marked,count,&added_count);
    atomic_store(&edit_done,true);
    vTaskDelete(NULL);
}
static void start_edit(enum ListOperation action)
{
    operation=action;
    atomic_store(&edit_done,false);
    if(xTaskCreate(list_worker,"playlist_edit",6144,NULL,1,NULL)!=pdPASS){
        operation=LIST_IDLE;page_hint="内存不足";return;
    }
    page_hint="正在保存歌单";
}
static void close_picker(void)
{
    free(marked);marked=NULL;marked_count=0;
    strcpy(query,prior_query);filter();
    restore_cursor=prior_cursor;
    if(!query[0] && result_count){
        cursor=prior_cursor<result_count?prior_cursor:0;match_at(cursor,&selected);restore_cursor=0;
    }
}
static void poll_list_edit(void)
{
    if(operation==LIST_IDLE || !atomic_load(&edit_done))return;
    enum ListOperation completed=operation;operation=LIST_IDLE;
    if(edit_error){page_hint=edit_error;return;}
    if(completed==ADD_ONE){
        page=list_parent;
        if(page==LIBRARY && result_count)match_at(cursor,&selected);
        page_hint=notice="已加入歌单";add_hint_until=monotonic_ms()+1800;return;
    }
    size_t preferred=list_cursor;
    if(completed==ADD_MARKED)close_picker();
    char path[PLAYLIST_PATH];strcpy(path,browsed_list.path);
    browse_list(path,preferred);
    if(!page_hint && completed==ADD_MARKED)
        page_hint=added_count?"已加入歌单":"所选歌曲已在歌单中";
}
static void chosen_list(const char *path)
{
    if(!adding_song){browse_list(path,1);return;}
    snprintf(edit_path,sizeof edit_path,"%s",path);start_edit(ADD_ONE);
}
static void start_picker(void)
{
    if(list_scanning())return;
    if(!count){page_hint="暂无本地音乐";return;}
    marked=calloc((count+7)/8,1);
    if(!marked){page_hint="内存不足";return;}
    marked_count=0;strcpy(prior_query,query);prior_cursor=restore_cursor?restore_cursor:cursor;restore_cursor=0;
    query[0]=0;filter();page=PLAYLIST_PICK;page_hint=NULL;
}

static void name_list(bool rename_existing)
{
    const FileEntry *entry=files_selected();
    if(rename_existing && (shelf_create || !entry))return;
    page_hint=input_name_open(ui_english());
    if(!page_hint && rename_existing){
        page_hint=input_name_prefill(entry->name,strlen(entry->name)-5);
        if(page_hint)input_name_close();
    }
    if(!page_hint){renaming_list=rename_existing;page=PLAYLIST_NAME;}
}
static void name_keys(char k)
{
    if(k=='`'){input_name_close();page=PLAYLISTS;page_hint=NULL;return;}
    page_hint=NULL;
    if(k!='\n' || input_name_composing()){note_key(k);return;}
    char path[PLAYLIST_PATH],old[PLAYLIST_PATH];
    if(renaming_list){
        if(!files_path(old,sizeof old)){page_hint="歌单读取失败";return;}
        page_hint=list_rename(old,input_name_text(),path,sizeof path);
    }else page_hint=list_create(input_name_text(),path,sizeof path);
    if(page_hint)return;
    input_name_close();page=PLAYLISTS;files_focus(strrchr(path,'/')+1);shelf_create=false;
    if(!renaming_list){chosen_list(path);return;}
    if(!queue_detached && !strcasecmp(active_list.path,old)){strcpy(active_list.path,path);remember_list();}
}
static void shelf_move(int step)
{
    const FileBrowser *f=files_view();
    if(!f->total)return;
    if(shelf_create){
        shelf_create=false;
        if(step<0)files_move(-1);
    }else if(step<0 && f->cursor==0)shelf_create=true;
    else{
        shelf_create=step>0 && f->cursor+1==f->total;
        files_move(step);
    }
}
static void confirm_keys(char k)
{
    if(k=='`' || k=='\b'){page=confirm_parent;page_hint=NULL;return;}
    if(k!='\n')return;
    if(confirm_parent==PLAYLIST_TRACKS){start_edit(REMOVE_TRACK);return;}
    char path[PLAYLIST_PATH];
    if(!files_path(path,sizeof path) || !list_valid_path(path) || unlink(path)){
        page_hint="歌单读写失败";return;
    }
    if(!queue_detached && !strcasecmp(active_list.path,path)){
        queue_detached=true;remember_list();
    }
    files_refresh();shelf_create=!files_view()->total;page=PLAYLISTS;page_hint=NULL;
}
static void list_keys(char k)
{
    if(operation!=LIST_IDLE)return;
    if(page==PLAYLIST_NAME){name_keys(k);return;}
    if(page==PLAYLIST_CONFIRM){confirm_keys(k);return;}
    if(k=='\t' || k=='`' || k=='\b'){
        list_cancel();page_hint=NULL;
        if(k=='\t')music_choice=2;
        page=k=='\t'?MUSIC_MENU:page==PLAYLISTS?list_parent:PLAYLISTS;
        if(page==LIBRARY && result_count)match_at(cursor,&selected);
        return;
    }
    if(page==PLAYLISTS){
        if(k==';' || k=='.'){shelf_move(k=='.'?1:-1);page_hint=NULL;}
        else if(k=='n' || k=='N' || (k=='\n' && shelf_create))name_list(false);
        else if(!adding_song && (k=='r' || k=='R'))name_list(true);
        else if(!adding_song && !shelf_create && (k=='d' || k=='D')){
            confirm_parent=page;page=PLAYLIST_CONFIRM;page_hint=NULL;
        }else if(k=='\n'){
            char path[PLAYLIST_PATH];
            if(files_path(path,sizeof path))chosen_list(path);
        }
        return;
    }
    size_t n=browsed_list.count+1;
    if(k==';' || k=='.'){
        list_preselect=SIZE_MAX;list_cursor=(list_cursor+(k=='.'?1:n-1))%n;page_hint=NULL;
    }else if(k=='a' || k=='A' || (k=='\n' && !list_cursor))start_picker();
    else if(list_cursor && !list_scanning()){
        if(k=='d' || k=='D'){confirm_parent=page;page=PLAYLIST_CONFIRM;page_hint=NULL;}
        if(k=='\n'){
            size_t song,pos=list_cursor-1;
            if(!list_track(&browsed_list,pos,&song)){page_hint="歌单读取失败";return;}
            active_list=browsed_list;queue_detached=false;remember_list();reset_order(pos);
            paused=false;submitted=0;select_song(song);page=NOW_PLAYING;page_hint=NULL;
        }
    }
}
static void library_keys(char k)
{
    if(operation!=LIST_IDLE)return;
    bool picking=page==PLAYLIST_PICK;
    page_hint=NULL;
    if(k=='\t' || k=='`' || (k=='\b' && !query[0])){
        if(picking)close_picker();
        if(k=='\t')music_choice=picking?2:1;
        page=k=='\t'?MUSIC_MENU:picking?PLAYLIST_TRACKS:library_parent;
        return;
    }
    size_t n=strlen(query);
    if(k=='\b'){query[n-1]=0;restore_cursor=0;filter();return;}
    if(k>='A' && k<='Z')k+='a'-'A';
    if((k>='a' && k<='z') || (k>='0' && k<='9')){
        if(n+1<sizeof query){query[n]=k;query[n+1]=0;restore_cursor=0;filter();}
        return;
    }
    if(k=='\n' && picking){
        if(!marked_count && result_count && match_at(cursor,&selected)){
            marked[selected/8]|=1u<<(selected%8);
            marked_count=1;
        }
        if(marked_count)start_edit(ADD_MARKED);else page_hint="请选择歌曲";
        return;
    }
    if(!picking && k==' ' && count){toggle_music();return;}
    if(!result_count)return;
    if(k==';' || k=='.'){
        restore_cursor=0;cursor=(cursor+(k=='.'?1:result_count-1))%result_count;
        match_at(cursor,&selected);return;
    }
    if(!match_at(cursor,&selected))return;
    if(picking && k==' '){
        uint8_t *byte=marked+selected/8;uint8_t bit=1u<<(selected%8);
        if(*byte&bit)marked_count--;else marked_count++;
        *byte^=bit;
    }else if(!picking && k==']')open_lists(true,selected);
    else if(!picking && k=='\n'){use_library(selected);paused=false;select_song(selected);page=NOW_PLAYING;}
}
static void recent_keys(char k)
{
    if(k==96 || k=='\b' || k=='\t'){page=MUSIC_MENU;music_choice=4;page_hint=NULL;return;}
    if(k==',' || k=='/'){begin_recent(!recent_radio);return;}
    unsigned n=recent_count(recent_radio);
    if(!n)return;
    if(k==';' || k=='.'){
        unsigned old=recent_cursor;
        recent_cursor=(old+(k=='.'?1:n-1))%n;
        if(old/4!=recent_cursor/4)recent_rows_load();
        page_hint=NULL;return;
    }
    if(k!='\n')return;
    RecentItem item;
    if(!recent_get(recent_radio,recent_cursor,&item)){page_hint="记录不可用";return;}
    if(!recent_radio){
        size_t song;
        if(!catalog_find(item.source,&song)){page_hint="歌曲已移动或删除";return;}
        page_hint=NULL;
        if(!radio_chosen && track_loaded() && index_now==song && !queue_ended)paused=false;
        else {use_library(song);paused=false;select_song(song);}
        page=NOW_PLAYING;
        return;
    }
    if(!station_list())return;
    RadioCatalog *c=&stations->catalog;
    uint64_t key=radio_key(item.source);
    if(radio_state==RADIO_ON && key==c->playing_key){page=RADIO_PLAYER;return;}
    snprintf(stations->tuned.name,sizeof stations->tuned.name,"%s",item.name);
    strcpy(stations->tuned.url,item.source);
    c->playing_key=key;c->only_saved=false;c->query[0]=0;
    radio_catalog_begin(c,0);
    stations->index=0;
    connect_station(RADIO_PLAYER);
}

static void music_menu_keys(char k)
{
    if(k=='`' || k=='\b'){
        station_home();
        return;
    }
    if(k==';' || k=='.'){music_choice=(music_choice+(k=='.'?1:4))%5;page_hint=NULL;return;}
    if(k=='\t' || k=='1')music_choice=0;
    else if(k=='2' || k=='f' || k=='F')music_choice=1;
    else if(k=='3' || k=='p' || k=='P')music_choice=2;
    else if(k=='4')music_choice=3;
    else if(k=='5' || k=='r' || k=='R')music_choice=4;
    else if(k!='\n')return;
    page_hint=NULL;
    // Give local browsing the same headroom as opening a file directly.
    // Only relinquish temporary boot sync. Background radio owns its Wi-Fi.
    if(music_choice<=2 && boot_sync && !radio_chosen){
        mark_music(sync_stop_tag);
        cancel_boot_sync();
    }
    switch(music_choice){
    case 0:page=radio_chosen?RADIO_PLAYER:NOW_PLAYING;break;
    case 1:open_library(MUSIC_MENU,k=='f' || k=='F');break;
    case 2:open_lists(false,0);break;
    case 3:station_list();break;
    case 4:begin_recent(false);break;
    }
}

static bool music_navigation(char k)
{
    if(page==RECENT){recent_keys(k);return true;}
    if(page==MUSIC_MENU){music_menu_keys(k);return true;}
    if(page==RADIO_STATIONS || page==RADIO_PLAYER){radio_keys(k);return true;}
    if(page==LIBRARY || page==PLAYLIST_PICK){library_keys(k);return true;}
    if(page==PLAYLISTS || page==PLAYLIST_TRACKS || page==PLAYLIST_NAME || page==PLAYLIST_CONFIRM){
        list_keys(k);return true;
    }
    if(page!=NOW_PLAYING && page!=LYRICS)return false;
    switch(k){
    case '\t':music_choice=0;page=MUSIC_MENU;page_hint=NULL;break;
    case 'p':case 'P':open_lists(false,0);break;
    case 'f':case 'F':restore_cursor=0;open_library(NOW_PLAYING,true);break;
    case 'a':case 'A':case ']':
        if(count)open_lists(true,index_now);
        break;
    case 'm':case 'M':
        play_mode=(play_mode+1)%MODE_COUNT;reset_order(queue_pos);
        mode_hint_until=monotonic_ms()+1700;prefs_dirty=true;notice=NULL;break;
    case 'l':case 'L':page=page==LYRICS?NOW_PLAYING:LYRICS;break;
    default:return false;
    }
    return true;
}

static bool extra_key(char k)
{
    if (page<FILE_HOME) return false;
    bool back=k=='`' || k=='\b';
    bool up=k==';' || k=='w',down=k=='.' || k=='s';
    if (wait_for_time && back && (page!=WIFI_PASSWORD || k=='`')) {
        memset(password,0,sizeof password);
        finish_time_sync("已取消 已断网");return true;
    }
    if (page==NOTE_EDIT) {
        if (k=='`') {
            page_hint=note_save_close();
            if (!page_hint) {files_open_root(FILES_NOTES);page=NOTES;}
        } else note_key(k);
        return true;
    }
    if(page==NOTE_RENAME){
        if(k=='`'){input_name_close();page=NOTES;page_hint=NULL;}
        else if(k=='\n' && !input_name_composing()){
            char leaf[256];
            page_hint=note_rename_commit(leaf,sizeof leaf);
            if(!page_hint){page=NOTES;files_focus(leaf);}
        }else{page_hint=NULL;note_key(k);}
        return true;
    }
    if(page==NOTES && (k=='r' || k=='R')){
        char path[512];
        if(files_path(path,sizeof path)){
            page_hint=note_rename_begin(path,ui_english());
            if(!page_hint)page=NOTE_RENAME;
        }
        return true;
    }
    if (page==NOTES && (k=='n' || k=='N')) {
        if (sd_ok) {page_hint=note_open(NULL,ui_english());if (!page_hint) page=NOTE_EDIT;}
        else page_hint="请插入存储卡后重启";
        return true;
    }
    if (page==FILE_DELETE) {
        if (erasing) return true;
        if (back) {page=FILE_LIST;page_hint=NULL;}
        else if (k=='\n') erase_start();
        return true;
    }
    if ((page==FILE_LIST || page==FILE_INFO) && (k=='d' || k=='D')) {
        if (files_selected()) {page=FILE_DELETE;page_hint=NULL;}
        return true;
    }
    if (page==TOOLBOX) {
        if (back) {page=HOME_SCREEN;menu=HOME_TOOLBOX;}
        else if (up || down) tool_cursor=(tool_cursor+(down?1:TOOL_COUNT-1))%TOOL_COUNT;
        else if (k=='\n' || (k>='1' && k<'1'+TOOL_COUNT)) {
            if (k!='\n') tool_cursor=k-'1';
            page=toolbox_page(tool_cursor);page_hint=NULL;
            if (page==LEVEL) level_enter();
        }
        return true;
    }
    if (page==CALCULATOR || page==TIMERS || page==POMODORO) {
        if (k=='`' && !(page==TIMERS && tool_editing())) {page=TOOLBOX;page_hint=NULL;}
        else if (page==POMODORO && k=='\t') {pomo_awake=!pomo_awake;prefs_dirty=true;}
        else tool_key(page,k,monotonic_ms());
        return true;
    }
    if (page==RECORDER) {
        if (recorder_active()) {
            if (back || k=='\n' || k==' ') page_hint=recorder_finish();
        } else if (preview_playing) {
            if (back || k=='\n' || k==' ' || k=='\t') stop_preview("试听已停止");
        } else if (back) {page=HOME_SCREEN;menu=4;page_hint=NULL;}
        else if (k=='\n' || k==' ') {
            if (!sd_ok) {page_hint="请插入存储卡后重启";return true;}
            cancel_boot_sync();suspend_track();page_hint=recorder_start();
        } else if (k=='\t' && recorder_saved()[0]) {
            start_preview(recorder_saved());
        } else if (k=='l' || k=='L' || k=='\t') {
            if (!sd_ok) {page_hint="请插入存储卡后重启";return true;}
            mkdir("/sd/Recordings",0775);files_open_root(FILES_RECORDINGS);
            page=RECORDING_LIST;page_hint=NULL;
        }
        return true;
    }
    if (page==IR_REMOTE) {
        page_hint=NULL;
        if (back) {remote_close();page=TOOLBOX;}
        else if (k==',' || k=='/') remote_select_profile(k=='/'?1:-1);
        else if (up || down) remote_select_key(down?1:-1);
        else if (k=='\n') page_hint=remote_send();
        else if (k=='\t') {
            if (!sd_ok) {page_hint="请插入存储卡后重启";return true;}
            mkdir("/sd/Remotes",0775);files_open_root(FILES_REMOTES);page=IR_FILES;
        }
        return true;
    }
    if (page==LEVEL || page==DIGITAL_CLOCK) {
        if (back) {if (page==LEVEL) page=TOOLBOX;else {menu=HOME_CLOCK;page=HOME_SCREEN;}page_hint=NULL;}
        else if (page==LEVEL && k=='\n') page_hint=level_zero()?NULL:"等待传感器读数";
        else if (page==LEVEL && k=='r') {level_reset();page_hint=NULL;}
        else if (page==DIGITAL_CLOCK && (k=='s' || k=='S')) {time_from_clock=true;start_time_sync();}
        else if (page==DIGITAL_CLOCK && k=='\t') {clock_awake=!clock_awake;prefs_dirty=true;}
        else if (page==DIGITAL_CLOCK && k=='\n') {
            time_from_clock=true;page=TIME_SETTINGS;menu=0;page_hint=NULL;
        }
        else if (page==DIGITAL_CLOCK && (k==',' || k=='/')) {
            clock_style=(clock_style+(k==','?2:1))%3;prefs_dirty=true;
        }
        return true;
    }
    if (page==TIME_SETTINGS) {
        if (back) {
            if (wait_for_time) network_enable(false);
            wait_for_time=false;page=time_from_clock?DIGITAL_CLOCK:SETTINGS;menu=time_from_clock?0:9;
            time_from_clock=false;page_hint=NULL;
        } else if (!wait_for_time && (up || down)) {menu=(menu+(down?1:2))%3;page_hint=NULL;}
        else if (!wait_for_time && k=='\n') {
            if (menu==1) start_time_sync();
            else if(menu==2){
                if(settings && nvs_set_u8(settings,"boot_sync",!auto_sync)==ESP_OK && nvs_commit(settings)==ESP_OK){
                    auto_sync=!auto_sync;
                    if(!auto_sync)cancel_boot_sync();
                    page_hint=auto_sync && !network_has_saved()?"请先保存 Wi-Fi":NULL;
                }else page_hint="设置保存失败";
            }else {
                cancel_boot_sync();
                char stamp[24];network_clock(stamp,sizeof stamp,true);
                strcpy(time_digits,"200001010000");
                if (stamp[0]) snprintf(time_digits,sizeof time_digits,"%.4s%.2s%.2s%.2s%.2s",
                                       stamp,stamp+5,stamp+8,stamp+11,stamp+14);
                time_cursor=0;page=TIME_EDIT;page_hint=NULL;
            }
        }
        return true;
    }
    if (page==TIME_EDIT) {
        if (k=='`') {page=TIME_SETTINGS;menu=0;page_hint=NULL;}
        else if (k==',' || k=='\b') {if (time_cursor) time_cursor--;}
        else if (k=='/') {if (time_cursor<11) time_cursor++;}
        else if (k>='0' && k<='9') {
            time_digits[time_cursor]=k;if (time_cursor<11) time_cursor++;page_hint=NULL;
        } else if (k=='\n') {
            if (clock_set_local(time_digits)) {page=TIME_SETTINGS;menu=0;page_hint="时间已保存";}
            else page_hint="日期或时间无效";
        }
        return true;
    }
    if (page==WIFI_PASSWORD) {
        size_t n=strlen(password);
        if (k=='\t') {memset(password,0,sizeof password);page=WIFI_LIST;page_hint=NULL;}
        else if (k=='\b') {if(n) password[n-1]=0;page_hint=NULL;}
        else if (k=='\n') {
            if (n<8 || (n==64 && strspn(password,"0123456789abcdefABCDEF")!=64)) page_hint="需 8–63 字符或 64 位十六进制";
            else select_network();
        } else if (k>=32 && k<=126 && n<64) {password[n]=k;password[n+1]=0;page_hint=NULL;}
        return true;
    }
    if (page==FILE_HOME || page==TRANSFER_MENU) {
        if (up || down || k==',' || k=='/') {
            unsigned n=page==FILE_HOME?2:3;menu=(menu+((up||k==',')?n-1:1))%n;
        }
        if (back) {
            if (page==FILE_HOME) {page=HOME_SCREEN;menu=1;}
            else {page=FILE_HOME;menu=1;}
        } else if (k=='\n') {
            page_hint=NULL;
            if (page==FILE_HOME) {
                page=menu?TRANSFER_MENU:FILE_LIST;menu=0;
                if (page==FILE_LIST) files_open_root(FILES_ALL);
            } else if (menu==0) {save_resume(true);preferences(true);request_disk_mode();}
            else if (menu==2) {
                if (!sd_ok) {page_hint="请插入存储卡后重启";return true;}
                suspend_track();
                boot_sync=false;
                if (!network_hotspot()) {page_hint="热点启动失败";return true;}
                network_read(&net);open_lan();
                if (!lan_active) network_enable(false);
            } else {
                if (!prepare_network()) {page_hint="无线启动失败";return true;}
                if (net.online) open_lan();
                else {page=WIFI_SETTINGS;wait_for_lan=true;page_hint="传输前请先连接 Wi-Fi";}
            }
        }
    } else if (page==FILE_LIST || page==PLAYLISTS || page==NOTES || page==RECORDING_LIST || page==IR_FILES || page==UPDATE_FILES || page==BOOK_SHELF) {
        page_hint=NULL;
        if (up || down) files_move(down?1:-1);
        if (back && !files_parent()) {
            if (page==NOTES) {page=HOME_SCREEN;menu=HOME_NOTES;}
            else if (page==RECORDING_LIST) {page=RECORDER;page_hint=NULL;}
            else if (page==IR_FILES) {page=IR_REMOTE;page_hint=NULL;}
            else if (page==UPDATE_FILES) {page=SETTINGS;menu=7;}
            else {bool shelf=page==BOOK_SHELF;page=shelf?HOME_SCREEN:FILE_HOME;menu=shelf?2:0;}
            return true;
        }
        if (k=='\n' && files_selected()) {
            if (files_selected()->folder) {if (!files_enter()) page_hint="目录路径过长";}
            else {
                char path[512];
                if (!files_path(path,sizeof path)) {page_hint="文件路径过长";return true;}
                if (page==NOTES) {page_hint=note_open(path,ui_english());if (!page_hint) page=NOTE_EDIT;return true;}
                const char *ext=strrchr(path,'.');
                if (page==RECORDING_LIST || (ext && !strcasecmp(ext,".wav") &&
                    (!strncasecmp(path,"/sd/Recordings/",15) ||
                    (!strncasecmp(path,MUSIC "/Recordings/",sizeof(MUSIC "/Recordings/")-1) && recorder_old_name(files_selected()->name))))) {
                    start_preview(path);return true;
                }
                if (page==IR_FILES) {
                    page_hint=remote_load(path);
                    if (!page_hint) page=IR_REMOTE;
                    return true;
                }
                if (page==UPDATE_FILES) {update_select(path);page=UPDATE_SCREEN;return true;}
                if (ext && !strcasecmp(ext,".txt")) {
                    if (book_open(path)) {book_parent=page;page=BOOK_READER;} else page_hint="无法打开电子书";
                    return true;
                }
                if (!strncasecmp(path,MUSIC "/",sizeof MUSIC)) {
                    size_t i;
                    if (catalog_find(path+sizeof MUSIC,&i)) {
                        use_library(i);paused=false;select_song(i);page=NOW_PLAYING;return true;
                    }
                }
                page=FILE_INFO;
            }
        }
    } else if (page==UPDATE_SCREEN) {
        UpdateStatus u;update_status(&u);
        if (u.state==UPDATE_WRITING) return true;
        if (u.state==UPDATE_DONE) {if (k=='\n') esp_restart();return true;}
        if (back) {page=UPDATE_FILES;page_hint=NULL;}
        else if (k=='\n' && u.state==UPDATE_READY) {
            preferences(true);suspend_track();network_enable(false);update_start();
        }
    } else if (page==BOOK_READER) {
        if (back) {book_close();page=book_parent;}
        else if (up || down || k==',' || k=='/' || k==' ') book_turn(up || k==','?-1:1);
    } else if (page==FILE_INFO) {if (back || k=='\n') page=FILE_LIST;}
    else if (page==LAN_TRANSFER) {if (back) exit_wireless();}
    else if (page==WIFI_SETTINGS) {
        if (back) {
            page=wait_for_time?TIME_SETTINGS:wait_for_lan?TRANSFER_MENU:SETTINGS;
            menu=(wait_for_time || wait_for_lan)?1:5;
            if (wait_for_lan && transfer_changed()) {preferences(true);esp_restart();}
            network_enable(false);wait_for_lan=wait_for_time=false;page_hint=NULL;
        } else if (k=='\n' && !net.joining) {
            if (!network_enabled()) {
                page_hint=prepare_network()?"Wi-Fi 已启用":"无线启动失败";
                return true;
            }
            ap_cursor=0;page=WIFI_LIST;
            page_hint=network_scan()?NULL:"扫描请求失败";
        }
    } else if (page==WIFI_LIST) {
        if (back) {page=WIFI_SETTINGS;page_hint=NULL;}
        else if (k=='r') page_hint=network_scan()?NULL:"扫描请求失败";
        else if (net.count && !net.scanning) {
            if (up || down) ap_cursor=(ap_cursor+(down?1:net.count-1))%net.count;
            if (k=='\n') {
                chosen=net.aps[ap_cursor];password[0]=0;
                if (!chosen.supported) page_hint="此网络认证方式暂不支持";
                else if (chosen.secured) {page=WIFI_PASSWORD;page_hint=NULL;}
                else select_network();
            }
        }
    }
    return true;
}

static void adjust_volume(int step)
{
    int value=output_volume()+step;
    value=value<0?0:value>100?100:value;
    if (use_usb) {usb_volume=value;dac_set_volume(value);}
    else board_volume=value;
    prefs_dirty=true;
}

static bool volume_key(char k)
{
    if (k!='-' && k!='=' && k!='+' && k!=KEY_VOLUME_DOWN_10 && k!=KEY_VOLUME_UP_10) return false;
    int step=(k==KEY_VOLUME_DOWN_10 || k==KEY_VOLUME_UP_10)?10:1;
    adjust_volume((k=='-' || k==KEY_VOLUME_DOWN_10)?-step:step);
    overlay=OVERLAY_VOLUME;overlay_changed=xTaskGetTickCount();
    return true;
}

static void adjust_brightness(int delta)
{
    int value=(int)brightness+delta;
    brightness=value<5?5:value>100?100:value;
    board_brightness(brightness);
    prefs_dirty=true;
}

static bool playback_key(char k)
{
    if(k=='\n')return page==NOW_PLAYING || page==RADIO_PLAYER;
    if(k!=' ')return false;
    return page==NOW_PLAYING || page==LYRICS || page==RADIO_PLAYER ||
           page==LIBRARY || page==MUSIC_MENU || page==HOME_SCREEN || page==RADIO_STATIONS;
}

static void key_action(char k)
{
    if(k==KEY_DIM || k==KEY_BRIGHTEN){
        adjust_brightness(k==KEY_DIM?-5:5);
        overlay=OVERLAY_LIGHT;
        overlay_changed=xTaskGetTickCount();
        return;
    }
    if (page!=WIFI_PASSWORD && page!=NOTE_EDIT && page!=NOTE_RENAME && page!=PLAYLIST_NAME && page!=CALCULATOR && volume_key(k)) return;
    if(stations && stations->paused_by_unplug && playback_key(k)){
        radio_toggle();return;
    }
    if(radio_state==RADIO_CLOSING)return;
    if(!radio_chosen && k==' ' && (page==HOME_SCREEN || page==MUSIC_MENU) && count && track_loaded()){
        toggle_music();return;
    }
    if(radio_state==RADIO_JOIN && page==WIFI_SETTINGS && (k=='`' || k=='\b')){
        stop_station(RADIO_STATIONS,"已取消收听",RADIO_OFF);return;
    }
    // Let the worker finish any card access before handing Wi-Fi, storage
    // or the audio codec to an exclusive application. Replay the user's key.
    if(radio_chosen && radio_state!=RADIO_JOIN && k=='\n'){
        bool exclusive=(page==HOME_SCREEN && home_targets[menu]==RECORDER) ||
            (page==SETTINGS && (menu==5 || menu==7)) || page==TRANSFER_MENU;
        if(page==FILE_LIST && files_selected() && !files_selected()->folder){
            char path[512];
            if(files_path(path,sizeof path)){
                const char *ext=strrchr(path,'.');
                exclusive=ext && !strcasecmp(ext,".wav") &&
                    (!strncasecmp(path,"/sd/Recordings/",15) ||
                    (!strncasecmp(path,MUSIC "/Recordings/",sizeof(MUSIC "/Recordings/")-1) &&
                      recorder_old_name(files_selected()->name)));
            }
        }
        if(exclusive){
            if(radio_idle())release_stations();
            else {after_radio_key=k;stop_station(page,NULL,RADIO_OFF);return;}
        }
    }
    if (music_navigation(k) || extra_key(k)) return;
    if (seeking && (page==NOW_PLAYING || page==LYRICS) && (k=='`' || k=='\b')) {
        seeking=false;seek_pending=false;seek_direction=0;notice=NULL;return;
    }
    if (page==DEVICE_INFO) {
        if (k=='\t') memory_info=!memory_info;
        if (k=='`' || k=='\b' || k=='\n') {page=SETTINGS;menu=8;}
        return;
    }
    if (page==HOME_SCREEN) {
        if(k=='\t' && (radio_chosen || (count && track_loaded()))){
            page=radio_chosen?RADIO_PLAYER:NOW_PLAYING;page_hint=NULL;return;
        }
        if(radio_chosen && k==' '){stop_station(HOME_SCREEN,NULL,RADIO_OFF);return;}
        if (k==',' || k=='/') menu=(menu+(k=='/'?1:HOME_APPS-1))%HOME_APPS;
        if (k==';' || k=='w' || k=='.' || k=='s') {
            unsigned next=(menu/2+((k=='.' || k=='s')?1:HOME_PAGES-1))%HOME_PAGES;
            unsigned app=next*2+menu%2;
            menu=app<HOME_APPS?app:HOME_APPS-1;
        }
        if (k=='\n') {
            page=home_targets[menu];menu=0;page_hint=NULL;
            if(page==MUSIC_MENU)music_choice=0;
            if (page==NOTES) {if(sd_ok){mkdir("/sd/Notes",0775);notes_recover();}files_open_root(FILES_NOTES);}
            if (page==BOOK_SHELF) {if (sd_ok) mkdir("/sd/Books",0775);files_open_root(FILES_BOOKS);}
        }
        return;
    }
    if (page==SETTINGS) {
        if (k==';' || k=='w') menu=(menu+10)%11;
        if (k=='.' || k=='s') menu=(menu+1)%11;
        if (k=='`' || k=='\b') {page=HOME_SCREEN;menu=3;return;}
        if (page==SETTINGS && (k==',' || k=='/' || k=='\n')) {
            int step=k==','?-1:1;
            if (menu==0) adjust_volume(step);
            if (menu==1) adjust_brightness(step*10);
            if (menu==2) timeout_index=(timeout_index+(step>0?1:5))%6;
            if (menu==3) {int n=(int)key_volume+step*5;key_volume=n<0?0:n>100?100:n;board_click(key_volume);}
            if (menu<=3) prefs_dirty=true;
            if (menu==5 && k=='\n') {boot_sync=false;page=WIFI_SETTINGS;page_hint=network_enabled()?NULL:"回车启用 Wi-Fi";}
            if (menu==6) {accent=(accent+(step>0?1:3))%4;board_set_accent(accent);prefs_dirty=true;}
            if (menu==7 && k=='\n') {page=UPDATE_FILES;page_hint=NULL;files_open_root(FILES_UPDATES);}
            if (menu==8 && k=='\n') {page=DEVICE_INFO;memory_info=false;read_card_usage();}
            if (menu==10) {ui_set_english(!ui_english());prefs_dirty=true;}
            if (menu==9 && k=='\n') {time_from_clock=false;page=TIME_SETTINGS;menu=0;page_hint=NULL;}
        }
        return;
    }
    if (k=='`' || k=='\b') {page=page==NOW_PLAYING?MUSIC_MENU:NOW_PLAYING;menu=0;return;}
    if (!count) return;
    if (page==NOW_PLAYING || page==LYRICS) {
        if (k==';' || k=='.') {move_track(k=='.'?1:-1,false);return;}
        if (k==',' || k=='/') {seek_relative(k=='/');return;}
    }
    if (k==' ' || (page==NOW_PLAYING && k=='\n')) {
        toggle_music();
    }
}

static void serial_audio_poll(void)
{
    static TickType_t disconnected_at;
    if (usb_host_started) return;
    if (!usb_serial_jtag_is_connected()) {
        TickType_t now=xTaskGetTickCount();
        if (!disconnected_at) disconnected_at=now;
        if (now-disconnected_at<pdMS_TO_TICKS(2000)) return;
        if (debug_fd>=0) {close(debug_fd);debug_fd=-1;}
        dac_init();
        usb_host_started=true;
        return;
    }
    disconnected_at=0;
    char command;
    if (debug_fd<0 || read(debug_fd,&command,1)!=1) return;
    // A complete, newline-terminated USB message sets local time without Wi-Fi.
    static char stamp[15];
    static bool receiving_stamp;
    static unsigned stamp_len;
    static TickType_t stamp_started;
    if (receiving_stamp && xTaskGetTickCount()-stamp_started>pdMS_TO_TICKS(3000))
        receiving_stamp=false;
    if (command=='@') {
        receiving_stamp=true;stamp_len=0;stamp_started=xTaskGetTickCount();return;
    }
    if (receiving_stamp) {
        if (command=='\n' || command=='\r') {
            stamp[14]=0;
            bool ok=stamp_len==14 && clock_set_local(stamp);
            ESP_LOGI("clock","USB time %s",ok?"set":"invalid");receiving_stamp=false;
        } else if (command>='0' && command<='9' && stamp_len<14) stamp[stamp_len++]=command;
        else stamp_len=15;
        return;
    }
    if ((page==HOME_SCREEN && (command=='g' || command=='c')) ||
        (page==DIGITAL_CLOCK && (command=='\t' || command=='c'))) {
        last_input=xTaskGetTickCount();
        if (dark) {set_dark(false);}
    }
    if (command=='c' && (page==HOME_SCREEN || page==DIGITAL_CLOCK)) {
        if (page==HOME_SCREEN) {menu=HOME_CLOCK;key_action('\n');}
        else key_action('`');
    }
    if (page==DIGITAL_CLOCK && (command=='\t' || command=='s')) key_action(command);
    if (wait_for_time && command=='`') key_action(command);
    if (page==DIGITAL_CLOCK && command=='?') {
        char stamp_now[24];network_clock(stamp_now,sizeof stamp_now,true);
        ESP_LOGI("clock","face=%u keep_awake=%u timeout=%us dark=%u display=%s",
                 clock_style,clock_awake,timeouts[timeout_index],dark,stamp_now);
    }
    if (command=='g' && (page==HOME_SCREEN || page==DIGITAL_CLOCK || page==LEVEL)) {
        if (page!=LEVEL) {page=TOOLBOX;key_action('3');}
        else {key_action('`');key_action('`');}
    }
    if (page==LEVEL && command=='z') key_action('\n');
    if (page==LEVEL && command=='r') key_action('r');
    if (page==LEVEL && command=='?') {
        PlayerView v={0};level_view(&v);
        ESP_LOGI("level","valid=%d relative=%d samples=%u x10=%d y10=%d",v.level_valid,v.level_relative,v.level_samples,v.tilt_x,v.tilt_y);
    }
    if (command=='t' && (page==HOME_SCREEN || page==NOW_PLAYING || page==TIME_SETTINGS) &&
        !wait_for_time) start_time_sync();
    if (command=='w' && !radio_chosen && !wait_for_time && !wait_for_lan && !lan_active) {
        if (page==WIFI_SETTINGS) {network_enable(false);page=NOW_PLAYING;page_hint=NULL;}
        else if (page==HOME_SCREEN || page==NOW_PLAYING) {
            prepare_network();page=WIFI_SETTINGS;page_hint=NULL;
        }
    }
    // Allow a tethered display check even when the backlight is always on.
    if(command=='z' && (page==HOME_SCREEN || page==NOW_PLAYING)) {
        last_input=xTaskGetTickCount();
        set_dark(!dark);
        return;
    }
    if (command=='?' || command=='p' || command=='n' || command==';' || command=='.' || command==',' || command=='/' || command=='-' || command=='=') {
        if (command!='?' && !radio_chosen && count && (page==HOME_SCREEN || page==NOW_PLAYING || page==LIBRARY ||
            (page==TIME_SETTINGS && !wait_for_time))) {
            last_input=xTaskGetTickCount();
            if(dark)set_dark(false);
            page=NOW_PLAYING;
            key_action(command=='p'?'\n':command=='n'?'.':command);
        }
        ESP_LOGI("player","songs=%u song=%s loaded=%d paused=%d frames=%llu volume=%d status=%s",
                 (unsigned)count,current_name,track_loaded(),paused,(unsigned long long)submitted,
                 output_volume(),notice?notice:"OK");
        if (command=='?') {
            ESP_LOGI("player","dark=%u draws=%u timeout=%u position_ms=%u auto_sync=%u boot_sync=%u",dark,ui_draws(),
                     timeouts[timeout_index],(unsigned)(playback_position()/48),auto_sync,boot_sync);
            SwapStats stats;swap_stats(&stats);
            char clock[24];network_clock(clock,sizeof clock,true);
            ESP_LOGI("player","heap=%u largest=%u swap_kib=%u cache_kib=%u page_in=%u page_out=%u wifi=%d clock=%s",
                     (unsigned)esp_get_free_heap_size(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
                     (unsigned)stats.disk_kib,(unsigned)stats.resident_kib,(unsigned)stats.reads,(unsigned)stats.writes,
                     network_enabled(),clock);
        }
    }
}

static void poll_audio_output(void)
{
    bool lost=dac_take_loss();
    bool ready=dac_ready();
    if(ready==last_ready && !lost)return;
    last_ready=ready;
    bool disconnected=use_usb && (lost || !ready);
    if(preview_playing)stop_preview("试听已停止");
    if(disconnected){
        dac_gate(false);
        save_resume(true);
    }
    change_output(ready);
    if(disconnected || (ready && !use_usb)){
        // Never start the speaker on removal, including pending playback.
        paused=true;
        resume_after_erase=false;
        if(local_after_radio!=SIZE_MAX)local_was_paused=true;
        if(!radio_chosen && track_loaded() && !seeking)notice="已暂停  空格继续";
        stop_radio_on_usb_loss();
    }
}

static void poll_headset(TickType_t now)
{
    static unsigned clicks;
    static TickType_t pressed_at;
    char key;
    while ((key=dac_remote_key())!=0) {
        if (!use_usb || page==RECORDER || page==RECORDING_LIST) continue;
        if (volume_key(key)) {last_input=now;continue;}
        bool editing=page==PLAYLIST_NAME || page==PLAYLIST_PICK || page==PLAYLIST_CONFIRM;
        if(radio_chosen && editing && radio_state!=RADIO_ON)continue;
        if (key==' ' && (radio_chosen || count) &&
            (radio_chosen || track_loaded() || page==HOME_SCREEN || page==NOW_PLAYING || page==LYRICS || page==LIBRARY)) {
            if (clicks<3) clicks++;
            pressed_at=now;
        }
    }
    if (page==RECORDER || page==RECORDING_LIST || !use_usb || !dac_remote_online()) {clicks=0;return;}
    if (!clicks || now-pressed_at<pdMS_TO_TICKS(350)) return;
    if (clicks==1) {
        toggle_music();
    } else if(radio_chosen)step_station(clicks==2?1:-1);
    else if (count) move_track(clicks==2?1:-1,false);
    clicks=0;
}

void app_main(void)
{
    board_init();
    preferences(false);board_set_accent(accent);board_brightness(brightness);
    read_playback_reset();
    boot_disk_if_requested(adjust_brightness,preferences);
    board_boot_animation();
    ui_start();
    sd_ok=mount_sd();
    if (!sd_ok) notice="请插入存储卡后重启";
    else {
        recent_init();
        recorder_migrate();
        scan(MUSIC,0);
        count=catalog_count();
        if (count && !catalog_sort()) {count=0;catalog_error=true;}
        if (count && catalog_name(0,current_name,sizeof current_name)) {restore_resume();restore_list();filter();}
        if (catalog_error) notice="TF 卡曲库缓存不可用";
        else if (!count) notice="暂无本地音乐";
    }
    if (usb_serial_jtag_is_connected()) {
        debug_fd=open("/dev/secondary",O_RDONLY|O_NONBLOCK);
        ESP_LOGI("player","USB serial playback diagnostics; songs=%u fd=%d",(unsigned)count,debug_fd);
    } else {
        dac_init();
        usb_host_started=true;
    }
    network_init();
    publish();
    bool first_boot=update_confirm_boot();
    // Verify a freshly flashed USB install offline without changing preferences.
    begin_boot_sync(first_boot && debug_fd>=0);
    TickType_t poll=0, draw=0;
    last_input=xTaskGetTickCount();
    static int16_t block[2*SPEAKER_BLOCK_FRAMES];
    for (;;) {
        TickType_t now=xTaskGetTickCount();
        if (now-poll>=pdMS_TO_TICKS(20)) {
            poll=now;
            erase_poll();
            uint64_t now_ms=monotonic_ms();
            if(add_hint_until && now_ms>=add_hint_until){
                if(notice && !strcmp(notice,"已加入歌单"))notice=NULL;
                if(page_hint && !strcmp(page_hint,"已加入歌单"))page_hint=NULL;
                add_hint_until=0;
            }
            const char *alert=tool_tick(now_ms);
            if (alert) {
                timer_alert=alert;alert_until=now_ms+6000;last_input=now;
                if (dark) {set_dark(false);}
            }
            serial_audio_poll();
            poll_audio_output();radio_tick();poll_list_edit();
            search_step();
            if(page==PLAYLIST_TRACKS && list_scanning()){
                for(unsigned n=0;n<6 && list_scanning();n++){
                    const char *err=list_scan_step(&browsed_list);
                    if(err){page=PLAYLISTS;page_hint=err;break;}
                    if(!list_scanning() && list_preselect!=SIZE_MAX){
                        list_cursor=list_preselect>browsed_list.count?browsed_list.count:list_preselect;
                        list_preselect=SIZE_MAX;
                    }
                    if(xTaskGetTickCount()-now>=pdMS_TO_TICKS(2))break;
                }
            }
            char k=read_key(page!=WIFI_PASSWORD && page!=NOTE_EDIT && page!=NOTE_RENAME && page!=PLAYLIST_NAME && page!=CALCULATOR,page==HOME_SCREEN || page==RADIO_STATIONS);
            if (!dark && page==LEVEL) level_sample();
            if (!erasing) poll_headset(now);
            if (k) {
                last_input=now;
                if (dark) {
                    set_dark(false);
                    if (k==KEY_DIM || k==KEY_BRIGHTEN || playback_key(k) || (page==HOME_SCREEN && strchr(",/.;ws",k)) || recorder_active()) key_action(k);
                }
                else {if (key_volume && page!=RECORDER) board_click(key_volume);key_action(k);}
            }
            bool keep_lit=keep_screen_lit();
            if (!dark && !keep_lit && timeout_index && now-last_input>=pdMS_TO_TICKS(1000*timeouts[timeout_index])) {
                set_dark(true);
            }
            sample_playback();
            save_resume(paused && !seeking);
            if (page==BOOK_READER && now-last_input>=pdMS_TO_TICKS(1200) && now-draw>=pdMS_TO_TICKS(180)) book_save();
            if (prefs_dirty && now-last_input>=pdMS_TO_TICKS(750)) preferences(true);
            bool lyric_page=!dark && !paused && (page==LYRICS || page==NOW_PLAYING);
            if (k || alert || now-draw>=pdMS_TO_TICKS(lyric_page?80:180)) {
                refresh_network();
                publish();
                draw=now;
            }
        }
        if(stations && stations->catalog.scan)radio_catalog_step(&stations->catalog);
        if (recorder_active()) {
            const char *failure=recorder_poll();
            if (failure) page_hint=failure;
        }
        if (seeking) {seek_step();continue;}
        bool live=radio_state==RADIO_ON;
        dac_gate(use_usb && (!paused || preview_playing || live));
        speaker_pause(!use_usb && paused && !preview_playing && !live);
        if (preview_playing && preview_eof) {
            if (use_usb?(!dac_ready() || !xStreamBufferBytesAvailable(pcm)):speaker_idle())
                stop_preview("试听结束");
            vTaskDelay(pdMS_TO_TICKS(2));continue;
        }
        size_t block_frames=use_usb?512:SPEAKER_BLOCK_FRAMES;
        bool writable=use_usb ? dac_ready() && xStreamBufferSpacesAvailable(pcm)>=block_frames*4 : speaker_writable();
        if ((!live && ((paused && !preview_playing) || !track_loaded())) || !writable) {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        if(!live && !preview_playing && music_eof){
            if(use_usb?xStreamBufferBytesAvailable(pcm)==0:speaker_idle()){
                music_eof=false;move_track(1,true);publish();
            }else vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        int frames=live?radio_http_read(block,block_frames):track_read(block,block_frames);
        if(live && frames<=0){
            if(frames<0)stream_error(radio_http_status(),radio_http_retryable());
            vTaskDelay(pdMS_TO_TICKS(2));continue;
        }
        if (preview_playing && frames<=0) {
            if (frames<0) stop_preview("录音读取失败");else preview_eof=true;
            continue;
        }
        if (frames==0) {
            ESP_LOGI("player","end of track: %s, frames=%llu",current_name,(unsigned long long)submitted);
            music_eof=true;
            continue;
        }
        if (frames<0) {
            ESP_LOGE("player","decode failed after %llu frames",(unsigned long long)submitted);
            paused=true; notice="读取或解码失败"; publish(); continue;
        }
        // Record only a decoded track or stream, never a preview or failed tune.
        // Commit before queuing its first block, outside continuous playback.
        if(history_pending && !preview_playing && output_volume()>0){
            history_pending=false;
            bool ok=live?recent_add(true,stations->tuned.url,stations->tuned.name):
                         recent_add(false,current_name,NULL);
            if(!ok)ESP_LOGW("player","history unavailable");
            else if(page==RECENT && recent_radio==live)recent_rows_load();
        }
        for (int i=0;i<2*frames;i++) {
            unsigned amplitude=abs((int)block[i]);
            if (amplitude>peaks[i&1]) peaks[i&1]=amplitude;
        }
        if (use_usb) xStreamBufferSend(pcm,block,frames*4,0);
        else if (!speaker_play(block,frames,board_volume)) {
            ESP_LOGE("player","board audio rejected %d frames",frames);
            if(live)stop_station(page,"音频输出失败",RADIO_OFF);
            if (preview_playing) stop_preview("音频输出失败");
            paused=true; notice="扬声器启动失败"; continue;
        }
        if(live){
            radio_frames+=frames;
            radio_last_data=monotonic_ms();
            if(radio_frames-radio_stream_start>=48000*10)radio_retries=0;
        }
        else if (preview_playing) preview_frames+=frames;else submitted+=frames;
    }
}
