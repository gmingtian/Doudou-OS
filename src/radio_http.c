#include "radio.h"
#include "swap.h"
#include "formats.h"
#include "interface.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    char url[RADIO_URL],title[128];
    IcyReader icy;
    StreamBufferHandle_t bytes;
    bool primed,retryable,hls;
    atomic_uint written,taken,consumed;
    atomic_bool prefetch_done,card_error;
    uint8_t *ahead;
    char *scratch;
    atomic_bool cancel,done,connected;
    bool unsupported;
    const char *worker_error,*player_error;
} RadioSession;
static RadioSession *session;
static LiveAudio *decoder;
static bool using_aac;
static portMUX_TYPE title_lock=portMUX_INITIALIZER_UNLOCKED;

static bool enqueue(void *context,const uint8_t *data,size_t n)
{
    RadioSession *s=context;
    while(n && !atomic_load(&s->cancel)){
        size_t sent=xStreamBufferSend(s->bytes,data,n,pdMS_TO_TICKS(30));
        data+=sent;n-=sent;
    }
    return !n;
}
static void set_title(void *context,const char *title)
{
    RadioSession *s=context;
    portENTER_CRITICAL(&title_lock);
    snprintf(s->title,sizeof s->title,"%s",title);
    portEXIT_CRITICAL(&title_lock);
}
static esp_err_t headers(esp_http_client_event_t *event)
{
    if(event->event_id!=HTTP_EVENT_ON_HEADER)return ESP_OK;
    RadioSession *s=event->user_data;
    if(!strcasecmp(event->header_key,"icy-metaint")){
        char *end;unsigned long value=strtoul(event->header_value,&end,10);
        if(!*end && value<=0x7fffffff)s->icy.audio_left=s->icy.interval=value;
    }else if(!strcasecmp(event->header_key,"Content-Type")){
        const char *type=event->header_value;
        s->unsupported=!strncasecmp(type,"text/",5) || strcasestr(type,"mpegurl") ||
            strcasestr(type,"aac") || strcasestr(type,"ogg") || strcasestr(type,"mp4");
    }
    return ESP_OK;
}
static const char *receive_stream(RadioSession *s,esp_http_client_handle_t http)
{
    esp_http_client_set_header(http,"Icy-MetaData",
                               strstr(s->url,"://lhttp.qingting.fm/")?"0":"1");
    s->retryable=true;
    for(unsigned hops=0;hops<5 && !atomic_load(&s->cancel);hops++){
        memset(&s->icy,0,sizeof s->icy);s->unsupported=false;
        esp_http_client_set_timeout_ms(http,6500);
        if(esp_http_client_open(http,0)!=ESP_OK)return "电台连接失败";
        if(atomic_load(&s->cancel))return NULL;
        esp_http_client_set_timeout_ms(http,4500);
        if(esp_http_client_fetch_headers(http)<0)return "电台连接失败";
        int code=esp_http_client_get_status_code(http);
        if(code==301 || code==302 || code==303 || code==307 || code==308){
            if(esp_http_client_set_redirection(http)!=ESP_OK)return "电台跳转失败";
            esp_http_client_close(http);continue;
        }
        ESP_LOGI("radio","response=%d free=%u largest=%u",code,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        if(code!=200){
            s->retryable=code==408 || code==429 || code>=500;
            return "电台服务不可用";
        }
        if(s->unsupported){s->retryable=false;return "需要 MP3 直播源";}
        // Poll idle connections in short intervals so stop/tune remains responsive.
        esp_http_client_set_timeout_ms(http,900);
        int64_t received_at=esp_timer_get_time();
        atomic_store(&s->connected,true);
        uint8_t block[512];
        while(!atomic_load(&s->cancel)){
            int n=esp_http_client_read(http,(char*)block,sizeof block);
            if(n==-ESP_ERR_HTTP_EAGAIN && esp_timer_get_time()-received_at<10000000)continue;
            if(n<=0)return "直播连接已中断";
            received_at=esp_timer_get_time();
            if(!icy_feed(&s->icy,block,n,enqueue,set_title,s))break;
        }
        return NULL;
    }
    return "电台跳转失败";
}
// Only substitute the known Qingting public 64k MP3 endpoints. Preserve
// HTTPS and the original URL, including any user-defined stream parameters.
static bool manifest(const char *url,char *out,size_t n)
{
    const char *scheme=!strncmp(url,"https://",8)?"https:":!strncmp(url,"http://",7)?"http:":NULL;
    if(!scheme)return false;
    const char prefix[]="//lhttp.qingting.fm/live/";
    const char *id=url+strlen(scheme);
    if(strncmp(id,prefix,sizeof prefix-1))return false;
    id+=sizeof prefix-1;
    size_t len=strspn(id,"0123456789");
    if(!len || len>10 || strcmp(id+len,"/64k.mp3"))return false;
    return snprintf(out,n,"%s//ls.qingting.fm/live/%.*s.m3u8",scheme,(int)len,id)<(int)n;
}
// Accept only provider-owned AAC media URLs. Never follow arbitrary hosts
// from a playlist. At startup leave two entries behind the live edge.
static int select_segment(char *list,bool tls,uint32_t *next,char *out)
{
    const char tag[]="#EXT-X-MEDIA-SEQUENCE:";
    char *seq=strstr(list,tag);
    if(strncmp(list,"#EXTM3U",7) || !seq)return -1;
    char *end;
    seq+=sizeof tag-1;
    unsigned long first=strtoul(seq,&end,10);
    if(seq==end || (*end!='\r' && *end!='\n') || first>UINT32_MAX-32)return -1;
    char *urls[32],*save=NULL;
    unsigned count=0;
    for(char *p=strtok_r(list,"\r\n",&save);p;p=strtok_r(NULL,"\r\n",&save)){
        if(*p=='#'){
            if(!strncmp(p,"#EXT-X-KEY:",11))return -1;
            continue;
        }
        if(count==32)return -1;
        urls[count++]=p;
    }
    if(!count)return -1;
    if(*next>=first+count)return 0;
    unsigned i=!*next || *next<first?(count>2?count-3:0):*next-first;
    char *p=urls[i];
    if(!strncmp(p,"https:",6)){p+=6;tls=true;}
    else if(!tls && !strncmp(p,"http:",5))p+=5;
    if(strncmp(p,"//",2))return -1;
    char *host=p+2,*path=strchr(host,'/');
    if(!path || host+strspn(host,"abcdefghijklmnopqrstuvwxyz0123456789.-")!=path ||
       !((path-host>8 && !memcmp(path-8,".qtfm.cn",8)) ||
         (path-host>12 && !memcmp(path-12,".qingting.fm",12))) ||
       strncmp(path,"/live/",6) || !strstr(path,"/64k/") || !strstr(path,".aac") ||
       strpbrk(path," \t\\") || snprintf(out,RADIO_URL,"%s%s",tls?"https:":"http:",p)>=RADIO_URL)return -1;
    *next=first+i+1;
    return 1;
}
static unsigned queued(RadioSession *s)
{
    unsigned read=atomic_load(&s->taken);
    return atomic_load(&s->written)-read;
}
static int fetch_part(RadioSession *s,esp_http_client_handle_t http,char *buf,unsigned capacity,bool audio)
{
    if(esp_http_client_open(http,0)!=ESP_OK || atomic_load(&s->cancel))return -1;
    int64_t length=esp_http_client_fetch_headers(http);
    int status=esp_http_client_get_status_code(http);
    if(status!=200 || length<0 || length>capacity){
        ESP_LOGW("radio","HLS status=%d length=%lld",status,(long long)length);
        return -1;
    }
    unsigned total=0,pending=0;
    unsigned base=atomic_load(&s->written);
    // Reuse the 2 KiB codec scratch buffer. Coalesce short HTTP reads into
    // aligned writes and stop at the end of the TF ring before wrapping.
    while(!atomic_load(&s->cancel) && total<capacity){
        unsigned want=capacity-total;
        unsigned offset=(base+total)%SWAP_STREAM_SIZE;
        unsigned room=sizeof codec_input-offset%sizeof codec_input;
        if(audio && want>room)want=room;
        int n=esp_http_client_read(http,buf+(audio?pending:total),want);
        if(n<0)return -1;
        if(!n)break;
        if(audio){
            if(!total && (uint8_t)buf[0]!=255)return -1;
            pending+=n;
            if((unsigned)n==room){
                if(!swap_write(SWAP_STREAM,offset+n-pending,buf,pending))return -1;
                pending=0;
            }
        }
        total+=n;
        if(audio && (base+total)%4096==0)vTaskDelay(1);
        if(length && total==length)break;
    }
    if(!total || !esp_http_client_is_complete_data_received(http))return -1;
    if(audio){
        if(pending && !swap_write(SWAP_STREAM,(base+total-pending)%SWAP_STREAM_SIZE,buf,pending))return -1;
        // Publish only a complete segment. A failed request cannot poison the next frame.
        atomic_store(&s->written,base+total);
        atomic_store(&s->connected,true);
        ESP_LOGI("radio","AAC bytes=%u queued=%u heap=%u",total,queued(s),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
    }else buf[total]=0;
    return total;
}
static const char *receive_hls(RadioSession *s,esp_http_client_config_t *cfg)
{
    uint32_t next=0;
    unsigned stale=0,failures=0;
    char url[RADIO_URL];
    cfg->event_handler=NULL;
    cfg->timeout_ms=4500;
    while(!atomic_load(&s->cancel)){
        // One writer and one reader, each owning its own monotonic cursor.
        // A second 64 KiB segment fits without overwriting unplayed bytes.
        if(queued(s)>SWAP_STREAM_SIZE/2){vTaskDelay(pdMS_TO_TICKS(50));continue;}
        cfg->url=s->url;
        esp_http_client_handle_t h=esp_http_client_init(cfg);
        if(!h)return "内存不足";
        int len=fetch_part(s,h,s->scratch,2047,false);
        esp_http_client_cleanup(h);
        if(len<0){
            if(next && failures++==0 && !atomic_load(&s->cancel))continue;
            return "电台连接失败";
        }
        int found=select_segment(s->scratch,s->url[4]=='s',&next,url);
        if(found<0 || (!found && ++stale>6))return "电台服务不可用";
        if(!found){
            for(int i=0;i<15 && !atomic_load(&s->cancel);i++)vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        stale=0;
        if(atomic_load(&s->cancel))break;
        cfg->url=url;
        h=esp_http_client_init(cfg);
        if(!h)return "内存不足";
        len=fetch_part(s,h,s->scratch,SWAP_STREAM_SIZE/2,true);
        esp_http_client_cleanup(h);
        if(len<0){
            if(failures++==0 && !atomic_load(&s->cancel)){next--;continue;}
            return "直播连接已中断";
        }
        failures=0;
    }
    return NULL;
}

static void receiver(void *arg)
{
    RadioSession *s=arg;
    esp_http_client_config_t cfg={.url=s->url,.event_handler=headers,.user_data=s,
        .timeout_ms=6500,.buffer_size=1440,.buffer_size_tx=512,
        .user_agent="DoudouOS/0.2 (Internet Radio)",
        .crt_bundle_attach=esp_crt_bundle_attach,.disable_auto_redirect=true};
    if(s->hls)s->worker_error=receive_hls(s,&cfg);
    else {
        esp_http_client_handle_t http=esp_http_client_init(&cfg);
        s->worker_error=http?receive_stream(s,http):"内存不足";
        if(http)esp_http_client_cleanup(http);
    }
    atomic_store(&s->done,true);
    vTaskDelete(NULL);
}
bool radio_http_prepare(const char *url)
{
    if(session)return false;
    char temp[80];
    bool aac=url && manifest(url,temp,sizeof temp);
    if(decoder && aac!=using_aac)radio_http_release();
    if(!decoder){
        decoder=live_audio_create(aac);
        if(aac && !decoder){aac=false;decoder=live_audio_create(false);}
        using_aac=aac;
    }
    return decoder!=NULL;
}
void radio_http_release(void)
{
    if(session)return;
    live_audio_free(decoder);
    decoder=NULL;
}
bool radio_http_retryable(void)
{
    if(session && session->hls)return true;
    return session && !session->player_error && atomic_load(&session->done) && session->retryable;
}
// Reuse the idle metadata task for TF reads, keeping FAT seeks out of
// the audio deadline without allocating another FreeRTOS task stack.
enum { AHEAD=2048 };
_Static_assert(SWAP_STREAM_SIZE%sizeof codec_input==0,"unaligned stream ring");
static void prefetch(void *arg)
{
    RadioSession *s=arg;
    while(!atomic_load(&s->cancel)){
        unsigned pos=atomic_load(&s->taken),used=pos-atomic_load(&s->consumed);
        unsigned available=atomic_load(&s->written)-pos;
        if(!available || used>AHEAD-1024){
            vTaskDelay(pdMS_TO_TICKS(10));continue;
        }
        unsigned size=used==0 && pos%AHEAD==0?AHEAD:1024-pos%1024;
        if(size>available)size=available;
        if(!swap_read(SWAP_STREAM,pos%SWAP_STREAM_SIZE,s->ahead+pos%AHEAD,size)){
            atomic_store(&s->card_error,true);break;
        }
        atomic_store(&s->taken,pos+size);
    }
    atomic_store(&s->prefetch_done,true);
}
bool radio_http_start(const char *url,bool direct)
{
    if(session || strlen(url)>=RADIO_URL || !radio_http_prepare(direct?NULL:url))return false;
    live_audio_reset(decoder);
    RadioSession *s=calloc(1,sizeof *s);if(!s)return false;
    s->hls=using_aac;
    if(s->hls){
        manifest(url,s->url,sizeof s->url);
        s->scratch=(char*)codec_input;
    }else{
        snprintf(s->url,sizeof s->url,"%s",url);
        s->bytes=xStreamBufferCreate(6144,1);
    }
    if(s->hls)s->ahead=malloc(AHEAD);
    if((!s->bytes && !s->ahead) || xTaskCreatePinnedToCore(receiver,"radio_http",6144,s,1,NULL,1)!=pdPASS){
        if(s->bytes)vStreamBufferDelete(s->bytes);
        free(s->ahead);free(s);return false;
    }
    if(s->hls && !media_worker_submit(prefetch,s)){
        atomic_store(&s->prefetch_done,true);
        s->player_error="直播连接已中断";
    }
    session=s;return true;
}
void radio_http_cancel(void){if(session)atomic_store(&session->cancel,true);}
bool radio_http_reap(void)
{
    if(!session)return true;
    if(!atomic_load(&session->done))return false;
    if(session->hls && !atomic_load(&session->prefetch_done))return false;
    free(session->ahead);
    if(session->bytes)vStreamBufferDelete(session->bytes);
    free(session);session=NULL;return true;
}
const char *radio_http_status(void)
{
    if(!session)return NULL;
    if(session->player_error)return session->player_error;
    if(atomic_load(&session->done))return session->worker_error;
    return atomic_load(&session->connected)?"正在缓冲":"正在连接电台";
}
void radio_http_title(char *out,size_t n)
{
    if(!session){out[0]=0;return;}
    portENTER_CRITICAL(&title_lock);snprintf(out,n,"%s",session->title);portEXIT_CRITICAL(&title_lock);
}
static size_t pull_bytes(void *context,uint8_t *dst,size_t n)
{
    return n?xStreamBufferReceive((StreamBufferHandle_t)context,dst,n,0):0;
}
static size_t pull_swap(void *context,uint8_t *dst,size_t n)
{
    RadioSession *s=context;
    unsigned pos=atomic_load(&s->consumed);
    unsigned available=atomic_load(&s->taken)-pos;
    if(n>available)n=available;
    if(!n)return 0;
    unsigned offset=pos%AHEAD;
    if(n>AHEAD-offset)n=AHEAD-offset;
    memcpy(dst,s->ahead+offset,n);
    atomic_store(&s->consumed,pos+n);
    return n;
}
int radio_http_read(int16_t *out,size_t frames)
{
    RadioSession *s=session;
    if(!s || s->player_error)return -1;
    if(s->hls){
        if(atomic_load(&s->card_error)){s->player_error="直播连接已中断";return -1;}
        if(!s->primed && atomic_load(&s->taken)<AHEAD && !atomic_load(&s->done))return 0;
        s->primed=true;
        int n=live_audio_read(decoder,pull_swap,s,out,frames);
        if(n<0)s->player_error="直播连接已中断";
        if(!n && atomic_load(&s->done) && atomic_load(&s->written)==atomic_load(&s->consumed))return -1;
        return n;
    }
    if(!s->primed){
        size_t buffered=xStreamBufferBytesAvailable(s->bytes);
        if(buffered<3072 && !atomic_load(&s->done))return 0;
        if(!buffered)return -1;
        s->primed=true;
    }
    int n=live_audio_read(decoder,pull_bytes,s->bytes,out,frames);
    if(n<0){s->player_error="需要 MP3 直播源";return -1;}
    if(n==0 && !xStreamBufferBytesAvailable(s->bytes)){
        if(atomic_load(&s->done))return -1;
        s->primed=false;
    }
    return n;
}
int radio_http_kbps(void){return session?live_audio_kbps(decoder):0;}
