#include "network.h"
#include "esp_wifi.h"
#include "esp_random.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <sys/time.h>

typedef struct { char ssid[33], password[65]; bool secured; } Credentials;
typedef enum {JOIN,SCAN,STOP_NETWORK} RequestType;
typedef struct { RequestType type; Credentials credentials; } Request;
static QueueHandle_t requests;
static SemaphoreHandle_t mode_changed;
static portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
static NetworkState snapshot={.status="Wi-Fi 已关闭"};
static atomic_bool synchronized,streaming;
static esp_netif_t *station,*access_point;
static bool wifi_initialized, started, ntp_ready;
static nvs_handle_t store;

void network_transfer_power(bool active)
{
    static wifi_ps_type_t saved_mode;
    static bool restore_mode;
    if (active && !restore_mode && esp_wifi_get_ps(&saved_mode)==ESP_OK &&
        saved_mode!=WIFI_PS_NONE) {
        restore_mode=esp_wifi_set_ps(WIFI_PS_NONE)==ESP_OK;
    } else if (!active && restore_mode && esp_wifi_set_ps(saved_mode)==ESP_OK) {
        restore_mode=false;
    }
}

static void time_received(struct timeval *unused) { atomic_store(&synchronized,true); }

static bool init_stack(void)
{
    if (esp_netif_init()!=ESP_OK) return false;
    esp_err_t e=esp_event_loop_create_default();
    return e==ESP_OK || e==ESP_ERR_INVALID_STATE;
}
static bool init_driver(void)
{
    if (!wifi_initialized) {
        wifi_init_config_t cfg=WIFI_INIT_CONFIG_DEFAULT();
        if (esp_wifi_init(&cfg)!=ESP_OK) return false;
        wifi_initialized=true;
    }
    return true;
}
static bool start_radio(void)
{
    if (started) return true;
    if (!station && (!init_stack() || !(station=esp_netif_create_default_wifi_sta()))) return false;
    if (!init_driver()) return false;
    if (esp_wifi_set_storage(WIFI_STORAGE_RAM)!=ESP_OK ||
        esp_wifi_set_mode(WIFI_MODE_STA)!=ESP_OK || esp_wifi_start()!=ESP_OK) return false;
    // Keep the narrower channel during live audio. Bulk file transfers use HT40.
    wifi_bandwidth_t width=atomic_load(&streaming)?WIFI_BW_HT20:WIFI_BW_HT40;
    esp_err_t bandwidth=esp_wifi_set_bandwidth(WIFI_IF_STA,width);
    if (bandwidth!=ESP_OK) ESP_LOGW("network","bandwidth request: %s",esp_err_to_name(bandwidth));
    started=true;
    return true;
}

static void stop_radio(void)
{
    if (ntp_ready) {esp_netif_sntp_deinit();ntp_ready=false;}
    if (started) {
        esp_err_t err=esp_wifi_stop();
        if (err!=ESP_OK) {ESP_LOGE("network","stop: %s",esp_err_to_name(err));return;}
        started=false;
    }
    if (wifi_initialized) {
        esp_err_t err=esp_wifi_deinit();
        if (err==ESP_OK) wifi_initialized=false;
        else ESP_LOGE("network","deinit: %s",esp_err_to_name(err));
    }
}

static bool join(const Credentials *c)
{
    wifi_config_t config={0};
    memcpy(config.sta.ssid,c->ssid,strnlen(c->ssid,sizeof config.sta.ssid));
    memcpy(config.sta.password,c->password,strnlen(c->password,sizeof config.sta.password));
    config.sta.threshold.authmode=c->secured?WIFI_AUTH_WPA2_PSK:WIFI_AUTH_OPEN;
    config.sta.sae_pwe_h2e=WPA3_SAE_PWE_BOTH;
    config.sta.failure_retry_cnt=2;
    esp_wifi_disconnect();
    return esp_wifi_set_config(WIFI_IF_STA,&config)==ESP_OK && esp_wifi_connect()==ESP_OK;
}

static void publish(NetworkState *s)
{
    s->synced=atomic_load(&synchronized);
    portENTER_CRITICAL(&lock);
    snapshot=*s;
    portEXIT_CRITICAL(&lock);
}

static void scan_aps(NetworkState *s)
{
    s->scanning=true;
    s->status="正在扫描";
    publish(s);
    wifi_ap_record_t *records=calloc(NETWORK_ROWS,sizeof *records);
    esp_err_t e=records?esp_wifi_scan_start(NULL,true):ESP_ERR_NO_MEM;
    uint16_t n=NETWORK_ROWS;
    if (e==ESP_OK) {
        e=esp_wifi_scan_get_ap_records(&n,records);
        if (e!=ESP_OK) esp_wifi_clear_ap_list();
    }
    s->count=0;
    for (unsigned i=0;e==ESP_OK && i<n;i++) {
        wifi_ap_record_t *r=&records[i];
        if (!r->ssid[0]) continue;
        unsigned k=0;
        while (k<s->count && strcmp(s->aps[k].ssid,(char *)r->ssid)) k++;
        if (k<s->count) continue;
        NetworkAP *ap=&s->aps[s->count++];
        snprintf(ap->ssid,sizeof ap->ssid,"%s",r->ssid);
        ap->rssi=r->rssi;
        ap->secured=r->authmode!=WIFI_AUTH_OPEN;
        ap->supported=!ap->secured || r->authmode==WIFI_AUTH_WPA2_PSK ||
            r->authmode==WIFI_AUTH_WPA_WPA2_PSK || r->authmode==WIFI_AUTH_WPA3_PSK ||
            r->authmode==WIFI_AUTH_WPA2_WPA3_PSK;
    }
    s->scanning=false;
    free(records);
    s->status=e!=ESP_OK?"扫描失败，可重扫":s->online?"已连接":s->count?"选择网络":"未找到网络";
}

static void worker(void *unused)
{
    NetworkState s={.status="未连接"};
    Credentials saved={0}, target={0};
    size_t size=sizeof saved;
    bool remembered=nvs_open("network",NVS_READWRITE,&store)==ESP_OK &&
        nvs_get_blob(store,"saved",&saved,&size)==ESP_OK && size==sizeof saved && saved.ssid[0];
    bool persist=false;
    TickType_t attempt=0, retry=xTaskGetTickCount();
    for (;;) {
        Request r;
        bool command=xQueueReceive(requests,&r,pdMS_TO_TICKS(200))==pdTRUE;
        TickType_t now=xTaskGetTickCount();
        if (command && r.type==STOP_NETWORK) {
            stop_radio();
            if (wifi_initialized) {
                remembered=false;persist=false;
                s=(NetworkState){.status="无线关闭失败"};
                publish(&s);
                xSemaphoreGive(mode_changed);
                continue;
            }
            if (station) {esp_netif_destroy_default_wifi(station);station=NULL;}
            if (store) {nvs_close(store);store=0;}
            s=(NetworkState){.status="Wi-Fi 已关闭"};
            publish(&s);
            xSemaphoreGive(mode_changed);
            vTaskDelete(NULL);
            return;
        }
        bool auto_join=!command && remembered && !s.online && !s.joining &&
            (int32_t)(now-retry)>=0;
        if (command || auto_join) {
            if (!start_radio()) {s.status="无线启动失败";retry=now+pdMS_TO_TICKS(30000);}
            else if (command && r.type==SCAN) {
                if (!s.joining) scan_aps(&s);
            } else {
                target=auto_join?saved:r.credentials;
                persist=!auto_join;
                // A user-selected network takes priority until another selection or reboot.
                if (persist) remembered=false;
                s.online=false;s.ip[0]=0;
                snprintf(s.ssid,sizeof s.ssid,"%s",target.ssid);
                s.joining=join(&target);
                s.status=s.joining?"正在连接":"连接失败";
                attempt=now;
                retry=now+pdMS_TO_TICKS(30000);
            }
        }
        if (started) {
            wifi_ap_record_t ap;
            esp_netif_ip_info_t ip;
            bool online=esp_wifi_sta_get_ap_info(&ap)==ESP_OK &&
                !strcmp((char *)ap.ssid,target.ssid) &&
                esp_netif_get_ip_info(station,&ip)==ESP_OK && ip.ip.addr;
            if (online && !s.online) {
                s.joining=false;s.status="已连接";
                snprintf(s.ip,sizeof s.ip,IPSTR,IP2STR(&ip.ip));
                if (persist) {
                    saved=target;remembered=true;persist=false;
                    if (!store || nvs_set_blob(store,"saved",&saved,sizeof saved)!=ESP_OK ||
                        nvs_commit(store)!=ESP_OK) s.status="已连接，保存失败";
                }
                if (!ntp_ready) {
                    esp_sntp_config_t conf=ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
                    conf.wait_for_sync=false;conf.sync_cb=time_received;
                    ntp_ready=esp_netif_sntp_init(&conf)==ESP_OK;
                } else esp_netif_sntp_start();
            } else if (!online && s.online) {
                s.ip[0]=0;s.status="连接已断开";retry=now+pdMS_TO_TICKS(3000);
            } else if (!online && s.joining && now-attempt>pdMS_TO_TICKS(20000)) {
                esp_wifi_disconnect();s.joining=false;s.status="连接失败，检查密码";
            }
            if (online) snprintf(s.ip,sizeof s.ip,IPSTR,IP2STR(&ip.ip));
            s.online=online;
        }
        publish(&s);
    }
}
bool network_has_saved(void)
{
    nvs_handle_t handle;
    if(nvs_open("network",NVS_READONLY,&handle)!=ESP_OK)return false;
    Credentials saved={0};
    size_t n=sizeof saved;
    bool ok=nvs_get_blob(handle,"saved",&saved,&n)==ESP_OK && n==sizeof saved && saved.ssid[0];
    nvs_close(handle);
    return ok;
}
void network_init(void)
{
    setenv("TZ","CST-8",1);tzset();
}
bool network_enabled(void) {return requests || access_point;}
bool network_start_radio(void)
{
    atomic_store(&streaming,true);
    if(network_enable(true))return true;
    atomic_store(&streaming,false);
    return false;
}
bool network_enable(bool enabled)
{
    if(!enabled)atomic_store(&streaming,false);
    // Only the player task controls the lifetime of the worker and its queue.
    if (access_point) {
        stop_radio();
        if (wifi_initialized) return false;
        esp_netif_destroy_default_wifi(access_point);access_point=NULL;
        NetworkState off={.status="Wi-Fi 已关闭"};publish(&off);
    }
    if (enabled==network_enabled()) return true;
    if (!enabled) {
        size_t before=esp_get_free_heap_size();
        Request stop={.type=STOP_NETWORK};
        xQueueSend(requests,&stop,portMAX_DELAY);
        xSemaphoreTake(mode_changed,portMAX_DELAY);
        if (wifi_initialized) return false;
        vSemaphoreDelete(mode_changed);vQueueDelete(requests);
        mode_changed=NULL;requests=NULL;
        ESP_LOGI("network","Wi-Fi off, heap %u -> %u",(unsigned)before,(unsigned)esp_get_free_heap_size());
        return true;
    }
    atomic_store(&synchronized,false);
    NetworkState waking={.status="正在启用 Wi-Fi"};
    publish(&waking);
    requests=xQueueCreate(1,sizeof(Request));
    mode_changed=xSemaphoreCreateBinary();
    if (!requests || !mode_changed || xTaskCreate(worker,"network",6144,NULL,3,NULL)!=pdPASS) {
        if (requests) vQueueDelete(requests);
        if (mode_changed) vSemaphoreDelete(mode_changed);
        requests=NULL;mode_changed=NULL;
        NetworkState failed={.status="无线启动失败"};publish(&failed);
        return false;
    }
    return true;
}
bool network_hotspot(void)
{
    if (!network_enable(false) || !init_stack()) return false;
    access_point=esp_netif_create_default_wifi_ap();
    if (!access_point) return false;
    wifi_config_t config={0};NetworkState state={.hotspot=true,.online=true,.status="热点已开启"};
    uint8_t mac[6];
    if (!init_driver() || esp_wifi_set_storage(WIFI_STORAGE_RAM)!=ESP_OK ||
        esp_wifi_set_mode(WIFI_MODE_AP)!=ESP_OK || esp_wifi_get_mac(WIFI_IF_AP,mac)!=ESP_OK) goto fail;
    snprintf(state.ssid,sizeof state.ssid,"Doudou-%02X%02X",mac[4],mac[5]);
    strcpy((char *)config.ap.ssid,state.ssid);
    static const char alphabet[]="ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    unsigned char entropy[12];esp_fill_random(entropy,sizeof entropy);
    for (unsigned i=0;i<sizeof entropy;i++) state.ap_password[i]=alphabet[entropy[i]&31];
    strcpy((char*)config.ap.password,state.ap_password);
    config.ap.authmode=WIFI_AUTH_WPA2_PSK;config.ap.channel=6;config.ap.max_connection=3;
    config.ap.ssid_len=strlen(state.ssid);
    if (esp_wifi_set_config(WIFI_IF_AP,&config)!=ESP_OK || esp_wifi_start()!=ESP_OK) goto fail;
    started=true;
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(access_point,&ip)!=ESP_OK || !ip.ip.addr) goto fail;
    snprintf(state.ip,sizeof state.ip,IPSTR,IP2STR(&ip.ip));
    publish(&state);return true;
fail:
    network_enable(false);return false;
}
void network_read(NetworkState *out)
{
    portENTER_CRITICAL(&lock);
    *out=snapshot;
    portEXIT_CRITICAL(&lock);
}
bool network_scan(void)
{
    Request r={.type=SCAN};
    return requests && xQueueSend(requests,&r,0)==pdTRUE;
}
bool network_join(const NetworkAP *ap,const char *password)
{
    Request r={0};
    snprintf(r.credentials.ssid,sizeof r.credentials.ssid,"%s",ap->ssid);
    snprintf(r.credentials.password,sizeof r.credentials.password,"%s",password);
    r.credentials.secured=ap->secured;
    return requests && xQueueSend(requests,&r,0)==pdTRUE;
}
void network_clock(char *out,unsigned size,bool full)
{
    out[0]=0;
    time_t now=time(NULL);
    struct tm local;
    if (!localtime_r(&now,&local) || local.tm_year<100) return;
    strftime(out,size,full?"%Y-%m-%d %H:%M:%S":"%H:%M",&local);
}

bool clock_set_local(const char *digits)
{
    size_t n=strlen(digits);
    if ((n!=12 && n!=14) || strspn(digits,"0123456789")!=n) return false;
    int year,month,day,hour,minute,second=0;
    if (n==14) second=10*(digits[12]-'0')+digits[13]-'0';
    if (sscanf(digits,"%4d%2d%2d%2d%2d",&year,&month,&day,&hour,&minute)!=5 ||
        year<2000 || year>2099 || month<1 || month>12 || day<1 || day>31 ||
        hour>23 || minute>59 || second>59) return false;
    struct tm local={.tm_year=year-1900,.tm_mon=month-1,.tm_mday=day,
                     .tm_hour=hour,.tm_min=minute,.tm_sec=second,.tm_isdst=-1};
    time_t timestamp=mktime(&local);
    if (timestamp==(time_t)-1 || local.tm_mon!=month-1 || local.tm_mday!=day) return false;
    struct timeval tv={.tv_sec=timestamp};
    return settimeofday(&tv,NULL)==0;
}
