#include "lifeme.h"
#include "player.h"
#include "volume_hold.h"
#include <stdatomic.h>
#include "freertos/queue.h"

// lifeme Hi-Fi Audio 3 (3302:3398), consumer report ID 2: E9, EA, CD, CF.
// Ignore its separate vendor report and voice-command button.
static StaticQueue_t queue_state;
static uint8_t queue_bytes[12], previous;
static QueueHandle_t presses;
static _Atomic bool online;
static usb_transfer_t *transfer;
static uint8_t iface;
static bool submitted, closing;
static portMUX_TYPE hold_lock=portMUX_INITIALIZER_UNLOCKED;
static VolumeHold hold;

bool dac_remote_online(void) {return atomic_load(&online);}

char dac_remote_key(void)
{
    if (!atomic_load(&online)) return 0;
    char key;
    if (xQueueReceive(presses,&key,0)==pdTRUE) return key;
    portENTER_CRITICAL(&hold_lock);
    key=volume_hold_poll(&hold,pdTICKS_TO_MS(xTaskGetTickCount()));
    portEXIT_CRITICAL(&hold_lock);
    return key;
}

static void receive(usb_transfer_t *t)
{
    submitted=false;
    if (closing || t->status!=USB_TRANSFER_STATUS_COMPLETED) {
        atomic_store(&online,false);
        return;
    }
    if (t->actual_num_bytes>=2 && t->data_buffer[0]==2) {
        uint8_t buttons=t->data_buffer[1]&7;
        uint8_t changed=buttons^previous;
        previous=buttons;
        if (changed&(REMOTE_LOUDER|REMOTE_QUIETER)) {
            char key=0;
            unsigned volume=buttons&(REMOTE_LOUDER|REMOTE_QUIETER);
            portENTER_CRITICAL(&hold_lock);
            uint32_t now=pdTICKS_TO_MS(xTaskGetTickCount());
            if (volume==(REMOTE_LOUDER|REMOTE_QUIETER)) hold.key=0;
            else if (volume) {
                volume_hold_event(&hold,volume==REMOTE_LOUDER?'=':'-',true,now);
            } else if (hold.key) key=volume_hold_event(&hold,hold.key,false,now);
            portEXIT_CRITICAL(&hold_lock);
            if (key) xQueueSend(presses,&key,0);
        }
        if (changed&buttons&REMOTE_PLAY) {
            char key=' ';
            xQueueSend(presses,&key,0);
        }
    }
    submitted=usb_host_transfer_submit(t)==ESP_OK;
    if (!submitted) atomic_store(&online,false);
}

bool lifeme_open(usb_host_client_handle_t client,usb_device_handle_t device,const usb_config_desc_t *config)
{
    const usb_device_desc_t *desc;
    if (usb_host_get_device_descriptor(device,&desc)!=ESP_OK ||
        desc->idVendor!=0x3302 || desc->idProduct!=0x3398) return false;
    const uint8_t *p=(const uint8_t *)config,*end=p+config->wTotalLength;
    bool hid=false;
    for (;end-p>=2 && p[0]>=2 && end-p>=p[0];p+=p[0]) {
        if (p[1]==4) {
            hid=p[0]>=9 && p[3]==0 && p[5]==3 && p[6]==0 && p[7]==0;
            if (hid) iface=p[2];
        }
        if (!hid || p[1]!=5 || p[0]<7 || !(p[2]&0x80) || (p[3]&3)!=3) continue;
        unsigned bytes=p[4]|((unsigned)p[5]<<8);
        if (bytes<2 || bytes>64 || usb_host_interface_claim(client,device,iface,0)!=ESP_OK) continue;
        if (!presses) presses=xQueueCreateStatic(sizeof queue_bytes,1,queue_bytes,&queue_state);
        if (presses && usb_host_transfer_alloc(bytes,0,&transfer)==ESP_OK) {
            transfer->device_handle=device;
            transfer->bEndpointAddress=p[2];
            transfer->callback=receive;
            transfer->num_bytes=bytes;
            previous=0;
            portENTER_CRITICAL(&hold_lock);
            hold.key=0;
            portEXIT_CRITICAL(&hold_lock);
            xQueueReset(presses);
            submitted=usb_host_transfer_submit(transfer)==ESP_OK;
            if (submitted) {atomic_store(&online,true);return true;}
            usb_host_transfer_free(transfer);transfer=NULL;
        }
        usb_host_interface_release(client,device,iface);
        return false;
    }
    return false;
}

void lifeme_close(usb_host_client_handle_t client,usb_device_handle_t device)
{
    if (!transfer) return;
    atomic_store(&online,false);
    closing=true;
    if (submitted) {
        usb_host_endpoint_halt(device,transfer->bEndpointAddress);
        usb_host_endpoint_flush(device,transfer->bEndpointAddress);
        while (submitted) usb_host_client_handle_events(client,portMAX_DELAY);
    }
    usb_host_interface_release(client,device,iface);
    usb_host_transfer_free(transfer);transfer=NULL;
    closing=false;
}
