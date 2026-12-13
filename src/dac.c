#include "player.h"
#include "usb_format.h"
#include "usb_audio.h"
#include "lifeme.h"
#include <stdatomic.h>
#include <string.h>
#include "usb/usb_host.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"

enum { PACKET = 192, FRAMES = 8, TRANSFERS = 3 };
static const char waiting[] = "请连接小尾巴";
static const char playing[] = "DAC 48 KHZ STEREO";
static _Atomic(const char *) status = waiting;
static _Atomic bool reserved;
static UsbFormat format;
static usb_transfer_t *feedback;
static uint32_t samples_q16, fraction;
bool usb_reserve(void) { bool free=false; return atomic_compare_exchange_strong(&reserved,&free,true); }
void usb_release(void) {reserved=false;}
void usb_report_ready(void) {status=playing;}
static _Atomic bool output_lost;
void usb_report_error(const char *reason)
{
    // Latch even a disconnect/reconnect between two player polls.
    if (atomic_exchange(&status,reason?reason:waiting)==playing)
        atomic_store(&output_lost,true);
}
bool dac_take_loss(void) {return atomic_exchange(&output_lost,false);}
static StreamBufferHandle_t source;
static portMUX_TYPE audio_lock=portMUX_INITIALIZER_UNLOCKED;
static _Atomic bool audible;
static _Atomic unsigned gain_q15;

void dac_set_volume(unsigned percent)
{
    if (percent>100) percent=100;
    // Half-scale ceiling, with finer steps near silence for sensitive earphones.
    unsigned gain=(percent*(100u+9u*percent)*16384u+50000u)/100000u;
    atomic_store(&gain_q15,gain);
}

void dac_gate(bool enable) { atomic_store(&audible,enable); }
void dac_discard(void)
{
    portENTER_CRITICAL(&audio_lock);
    if (source) xStreamBufferReset(source);
    portEXIT_CRITICAL(&audio_lock);
}
static usb_host_client_handle_t client;
static usb_device_handle_t device;
static usb_transfer_t *audio[TRANSFERS];
static unsigned pending;
static uint8_t address;
static bool gone, running, fault, claimed, owns_audio;
static const char *error_text;

const char *dac_status(void) { return atomic_load(&status); }
bool dac_ready(void) { return dac_status() == playing; }

static void daemon(void *arg)
{
    ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
    for (;;) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
    }
}

static void event(const usb_host_client_event_msg_t *msg, void *arg)
{
    if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) address = msg->new_dev.address;
    if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE && msg->dev_gone.dev_hdl == device) gone = true;
}

static void control_done(usb_transfer_t *t) { *(bool *)t->context = true; }

// All client callbacks and ownership transitions run on the same USB task.
static bool control(uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint32_t *rate)
{
    usb_transfer_t *t = NULL;
    bool done = false;
    if (usb_host_transfer_alloc(72, 0, &t) != ESP_OK) return false;
    usb_setup_packet_t *s = (usb_setup_packet_t *)t->data_buffer;
    *s = (usb_setup_packet_t){.bmRequestType=type, .bRequest=request, .wValue=value,
                             .wIndex=index, .wLength=rate ? 4 : 0};
    if (rate) memcpy(t->data_buffer+8, rate, 4);
    t->device_handle = device;
    t->bEndpointAddress = 0;
    t->num_bytes = 8 + ((type & 0x80) ? 64 : s->wLength);
    t->callback = control_done;
    t->context = &done;
    bool ok = usb_host_transfer_submit_control(client, t) == ESP_OK;
    if (ok) {
        while (!done) usb_host_client_handle_events(client, portMAX_DELAY);
        ok = t->status == USB_TRANSFER_STATUS_COMPLETED && !gone;
        if (ok && (type & 0x80) && rate) {
            ok = t->actual_num_bytes == 12;
            if (ok) memcpy(rate, t->data_buffer+8, 4);
        }
    }
    usb_host_transfer_free(t);
    return ok;
}

void usb_fill_pcm(uint8_t *data,size_t bytes)
{
    portENTER_CRITICAL(&audio_lock);
    size_t n=audible && source ? xStreamBufferReceive(source,data,bytes,0) : 0;
    portEXIT_CRITICAL(&audio_lock);
    int gain=atomic_load(&gain_q15);
    for (size_t i=0;i+sizeof(int16_t)<=n;i+=sizeof(int16_t)) {
        int16_t sample;
        memcpy(&sample,data+i,sizeof sample);
        int product=(int)sample*gain;
        sample=(product+(product<0?-16384:16384))/32768;
        memcpy(data+i,&sample,sizeof sample);
    }
    memset(data+n,0,bytes-n);
}

static bool queue_audio(usb_transfer_t *t)
{
    unsigned bytes=0;
    for (int i=0;i<FRAMES;i++) {
        fraction+=samples_q16;
        unsigned samples=fraction>>16;
        fraction&=0xffff;
        unsigned packet=samples*4;
        if (packet>format.max_packet) return false;
        t->isoc_packet_desc[i].num_bytes=packet;
        bytes+=packet;
    }
    usb_fill_pcm(t->data_buffer,bytes);
    t->num_bytes=bytes;
    if (usb_host_transfer_submit(t) != ESP_OK) return false;
    pending++;
    return true;
}

static void audio_done(usb_transfer_t *t)
{
    pending--;
    if (!running || gone || fault) return;
    if (t->status != USB_TRANSFER_STATUS_COMPLETED) { fault = true; return; }
    // Missed isochronous frames cannot be replayed. Keep subsequent frames on time.
    if (!queue_audio(t)) fault = true;
}

static void feedback_done(usb_transfer_t *t)
{
    pending--;
    if (!running || gone || fault) return;
    if (t->status!=USB_TRANSFER_STATUS_COMPLETED) {fault=true;return;}
    unsigned n=t->isoc_packet_desc[0].actual_num_bytes;
    uint8_t *p=t->data_buffer;
    if (t->isoc_packet_desc[0].status==USB_TRANSFER_STATUS_COMPLETED && (n==3 || n==4)) {
        uint32_t q=p[0]|p[1]<<8|(uint32_t)p[2]<<16;
        q=n==3 ? q<<2 : q|((uint32_t)p[3]<<24);
        if (q>=(47u<<16) && q<=(49u<<16)) samples_q16=q;
    }
    if (usb_host_transfer_submit(t)==ESP_OK) pending++;
    else fault=true;
}

static bool start_device(void)
{
    error_text = "USB 接口占用";
    if (usb_host_interface_claim(client,device,format.iface,format.alt)!=ESP_OK) return false;
    claimed=true;
    uint16_t index=format.clock<<8 | format.control;
    uint32_t rate=0;
    error_text = "USB 时钟失败";
    if (!control(0xa1,1,0x0100,index,&rate)) return false;
    if (rate!=48000) {
        rate=48000;
        if (!format.clock_writable || !control(0x21,1,0x0100,index,&rate) ||
            !control(0xa1,1,0x0100,index,&rate) || rate!=48000) return false;
    }
    error_text = "USB 模式失败";
    if (!control(1,11,format.alt,format.iface,NULL)) return false;
    fraction=0; samples_q16=48u<<16;
    if (format.feedback) {
        if (usb_host_transfer_alloc(format.feedback_bytes,1,&feedback)!=ESP_OK) return false;
        feedback->device_handle=device; feedback->bEndpointAddress=format.feedback;
        feedback->callback=feedback_done; feedback->num_bytes=format.feedback_bytes;
        feedback->isoc_packet_desc[0].num_bytes=format.feedback_bytes;
        if (usb_host_transfer_submit(feedback)!=ESP_OK) return false;
        pending++;
    }
    error_text = "USB 输出失败";
    for (int i=0; i<TRANSFERS; i++) {
        if (usb_host_transfer_alloc(196*FRAMES, FRAMES, &audio[i]) != ESP_OK) return false;
        audio[i]->device_handle = device;
        audio[i]->bEndpointAddress = format.endpoint;
        audio[i]->callback = audio_done;
        if (!queue_audio(audio[i])) return false;
    }
    return true;
}

static void close_device(void)
{
    running = false;
    lifeme_close(client,device);
    if (pending) {
        usb_host_endpoint_halt(device,format.endpoint);
        usb_host_endpoint_flush(device,format.endpoint);
        if (feedback) {
            usb_host_endpoint_halt(device,format.feedback); usb_host_endpoint_flush(device,format.feedback);
        }
        while (pending) usb_host_client_handle_events(client, portMAX_DELAY);
    }
    if (claimed) usb_host_interface_release(client,device,format.iface);
    if (feedback) {usb_host_transfer_free(feedback);feedback=NULL;}
    for (int i=0; i<TRANSFERS; i++) {
        if (audio[i]) usb_host_transfer_free(audio[i]);
        audio[i] = NULL;
    }
    usb_host_device_close(client, device);
    device = NULL;
    claimed = gone = fault = false;
}

static void client_task(void *arg)
{
    usb_host_client_config_t cfg = {.max_num_event_msg=8, .async={.client_event_callback=event}};
    esp_err_t err=usb_host_client_register(&cfg,&client);
    if (err!=ESP_OK) {
        ESP_LOGE("usb_audio","UAC2 client: %s",esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    for (;;) {
        usb_host_client_handle_events(client, portMAX_DELAY);
        if (device && (gone || fault)) {
            if (owns_audio) usb_report_error(gone?NULL:"请重新插入小尾巴");
            close_device();
            if (owns_audio) {usb_release();owns_audio=false;}
        }
        if (!address) continue;
        uint8_t addr = address;
        address = 0;
        if (device || usb_host_device_open(client, addr, &device) != ESP_OK) continue;
        const usb_config_desc_t *cfg;
        if (usb_host_get_active_config_descriptor(device,&cfg)!=ESP_OK) {
            close_device();
            continue;
        }
        owns_audio=usb_stereo_format((const uint8_t*)cfg,cfg->wTotalLength,&format) && usb_reserve();
        if (!owns_audio) {
            // The UAC1 driver can own the audio interfaces on this same device.
            if (!lifeme_open(client,device,cfg)) close_device();
            continue;
        }
        status = "正在连接 USB";
        running = start_device();
        if (running) {status=playing;lifeme_open(client,device,cfg);}
        else { usb_report_error(gone?NULL:error_text); close_device(); usb_release();owns_audio=false; }
    }
}

void dac_set_buffer(StreamBufferHandle_t audio_buffer)
{
    portENTER_CRITICAL(&audio_lock);
    source=audio_buffer;
    portEXIT_CRITICAL(&audio_lock);
}

void dac_init(void)
{
    TaskHandle_t lib_task=NULL;
    if (xTaskCreate(daemon,"usb_lib",4096,NULL,6,&lib_task)!=pdPASS) {
        status="USB 主机内存不足";
        return;
    }
    usb_host_config_t cfg = {.intr_flags=ESP_INTR_FLAG_LEVEL1};
    esp_err_t err=usb_host_install(&cfg);
    if (err!=ESP_OK) {
        ESP_LOGE("usb_audio","host install: %s",esp_err_to_name(err));
        vTaskDelete(lib_task);
        status="USB 主机启动失败";
        return;
    }
    xTaskNotifyGive(lib_task);
    uac1_init();
    if (xTaskCreate(client_task,"usb_audio",6144,NULL,5,NULL)!=pdPASS)
        ESP_LOGE("usb_audio","UAC2 task allocation failed");
}
