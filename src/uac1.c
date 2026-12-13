#include "usb_audio.h"
#include <stdatomic.h>
#include "usb/uac_host.h"
#include "freertos/queue.h"
#include "esp_log.h"

typedef struct {uint8_t addr, iface;} Connection;
static QueueHandle_t connects;
static _Atomic bool closed, error;

static void on_driver(uint8_t addr,uint8_t iface,uac_host_driver_event_t event,void *arg)
{
    if (event==UAC_HOST_DRIVER_EVENT_TX_CONNECTED) {
        Connection c={addr,iface};
        xQueueSend(connects,&c,0);
    }
}

static void on_device(uac_host_device_handle_t dev,uac_host_device_event_t event,void *arg)
{
    if (event==UAC_HOST_DRIVER_EVENT_DISCONNECTED) closed=true;
    if (event==UAC_HOST_DEVICE_EVENT_TRANSFER_ERROR) error=true;
}

static void writer(void *arg)
{
    static uint8_t block[1536];
    for (;;) {
        Connection c;
        xQueueReceive(connects,&c,portMAX_DELAY);
        if (!usb_reserve()) continue;
        uac_host_device_handle_t dev=NULL;
        closed=error=false;
        uac_host_device_config_t cfg={.addr=c.addr,.iface_num=c.iface,.buffer_size=8192,
                                       .buffer_threshold=2048,.callback=on_device};
        uac_host_stream_config_t stream={.channels=2,.bit_resolution=16,.sample_freq=48000};
        if (uac_host_device_open(&cfg,&dev)==ESP_OK && uac_host_device_start(dev,&stream)==ESP_OK) {
            usb_report_ready();
            while (!closed && !error) {
                usb_fill_pcm(block,sizeof block);
                esp_err_t ret=uac_host_device_write(dev,block,sizeof block,pdMS_TO_TICKS(100));
                if (ret!=ESP_OK) break;
            }
        }
        usb_report_error(closed?NULL:"USB 格式或传输失败");
        if (dev) uac_host_device_close(dev);
        usb_release();
    }
}
void uac1_init(void)
{
    connects=xQueueCreate(4,sizeof(Connection));
    TaskHandle_t writer_task=NULL;
    if (!connects || xTaskCreate(writer,"uac1_audio",4096,NULL,4,&writer_task)!=pdPASS) {
        if (connects) vQueueDelete(connects);
        connects=NULL;
        ESP_LOGE("usb_audio","UAC1 queue/task allocation failed");
        return;
    }
    uac_host_driver_config_t cfg={.create_background_task=true,.task_priority=5,
                                  .stack_size=4096,.core_id=0,.callback=on_driver};
    esp_err_t err=uac_host_install(&cfg);
    if (err!=ESP_OK) {
        vTaskDelete(writer_task);
        vQueueDelete(connects);connects=NULL;
        ESP_LOGE("usb_audio","UAC1 install: %s",esp_err_to_name(err));
    }
}
