#include "storage.h"
#include "interface.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "sd_protocol_defs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include <stdatomic.h>

static RTC_NOINIT_ATTR uint32_t boot_mode;
static const uint32_t usb_disk=0x55444b31;
static _Atomic bool attached;
static sdmmc_card_t raw_card;
static unsigned mounted_clock_khz;

unsigned storage_clock_khz(void)
{
    return mounted_clock_khz;
}

static esp_err_t tf_transaction(int slot,sdmmc_command_t *cmd)
{
    // This socket is used for memory cards. Start their initialization with
    // CMD0, including after a failed high-speed probe left card CRC enabled.
    const uint32_t io_reset=(uint32_t)SD_ARG_CMD52_WRITE |
        (SD_IO_CCCR_CTL << SD_ARG_CMD52_REG_SHIFT) | CCCR_CTL_RES;
    if (cmd->opcode==SD_IO_RW_DIRECT && cmd->arg==io_reset) return ESP_ERR_NOT_SUPPORTED;
    return sdspi_host_do_transaction(slot,cmd);
}

static esp_err_t prepare_bus(sdmmc_host_t *host,sdspi_device_config_t *slot)
{
    *host=(sdmmc_host_t)SDSPI_HOST_DEFAULT();
    host->do_transaction=tf_transaction;
    host->slot=SPI2_HOST;host->max_freq_khz=10000;
    *slot=(sdspi_device_config_t)SDSPI_DEVICE_CONFIG_DEFAULT();
    slot->host_id=host->slot;slot->gpio_cs=12;
    spi_bus_config_t bus={.mosi_io_num=14,.miso_io_num=39,.sclk_io_num=40,.quadwp_io_num=-1,.quadhd_io_num=-1};
    return spi_bus_initialize(host->slot,&bus,SPI_DMA_CH_AUTO);
}
bool mount_sd(void)
{
    sdmmc_host_t host;sdspi_device_config_t slot;
    if (prepare_bus(&host,&slot)!=ESP_OK) return false;
    esp_vfs_fat_sdmmc_mount_config_t mount={.max_files=10,.format_if_mount_failed=false};
    sdmmc_card_t *card;
    const int speeds[]={SDMMC_FREQ_HIGHSPEED,SDMMC_FREQ_DEFAULT,10000};
    for (size_t i=0;i<sizeof speeds/sizeof speeds[0];i++) {
        host.max_freq_khz=speeds[i];
        esp_err_t err=esp_vfs_fat_sdspi_mount("/sd",&host,&slot,&mount,&card);
        if (err==ESP_OK) {
            mounted_clock_khz=card->real_freq_khz;
            ESP_LOGI("storage","TF mounted at %u kHz",mounted_clock_khz);
            return true;
        }
        if (err==ESP_ERR_NO_MEM) break;
    }
    spi_bus_free(host.slot);
    return false;
}

void request_disk_mode(void)
{
    boot_mode=usb_disk;
    esp_restart();
}

static void usb_event(tinyusb_event_t *event,void *arg)
{
    if (event->id==TINYUSB_EVENT_ATTACHED) attached=true;
    if (event->id==TINYUSB_EVENT_DETACHED) attached=false;
}

static bool start_disk(tinyusb_msc_storage_handle_t *storage)
{
    sdmmc_host_t host;sdspi_device_config_t slot;
    sdspi_dev_handle_t dev;
    if (prepare_bus(&host,&slot)!=ESP_OK || host.init()!=ESP_OK ||
        sdspi_host_init_device(&slot,&dev)!=ESP_OK) return false;
    host.slot=dev;
    if (sdmmc_card_init(&host,&raw_card)!=ESP_OK) return false;
    tinyusb_msc_storage_config_t cfg={.medium.card=&raw_card,.fat_fs={.base_path="/disk",
        .config={.max_files=2,.format_if_mount_failed=false},.do_not_format=true},
        .mount_point=TINYUSB_MSC_STORAGE_MOUNT_USB};
    if (tinyusb_msc_new_storage_sdmmc(&cfg,storage)!=ESP_OK) return false;
    tinyusb_config_t usb=TINYUSB_DEFAULT_CONFIG(usb_event);
    return tinyusb_driver_install(&usb)==ESP_OK;
}

void boot_disk_if_requested(void (*adjust_light)(int),void (*prefs)(bool))
{
    bool requested=esp_reset_reason()==ESP_RST_SW && boot_mode==usb_disk;
    boot_mode=0;
    if (!requested) return;
    tinyusb_msc_storage_handle_t storage=NULL;
    bool ok=start_disk(&storage);
    int previous=-1;
    bool light_changed=false;
    for (;;) {
        tinyusb_msc_mount_point_t owner=TINYUSB_MSC_STORAGE_MOUNT_USB;
        if (ok) tinyusb_msc_get_storage_mount_point(storage,&owner);
        bool busy=ok && attached && owner==TINYUSB_MSC_STORAGE_MOUNT_USB;
        int state=!ok?0:busy?1:attached?2:3;
        if (state!=previous) {
            board_disk_screen(!ok?"存储卡初始化失败":busy?"电脑正在使用存储卡":attached?"已安全推出":"请连接电脑数据线",
                              busy?"请先在电脑上推出磁盘":"按 Esc 返回系统");
            previous=state;
        }
        char key=read_key(false,false);
        if (key==KEY_DIM || key==KEY_BRIGHTEN) {
            adjust_light(key==KEY_DIM?-5:5);
            light_changed=true;
        }
        if (!busy && (key=='`' || key=='\b')) {
            if (light_changed) prefs(true);
            esp_restart();
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
