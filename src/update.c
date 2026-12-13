#include "update.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
static UpdateStatus state;
static char selected[512];
static void progress(unsigned stage,unsigned percent,const char *msg)
{
    portENTER_CRITICAL(&lock);
    state.state=stage;state.percent=percent;state.message=msg;
    portEXIT_CRITICAL(&lock);
}
static const char *inspect(FILE *file,const esp_partition_t *slot,long *length,esp_app_desc_t *desc)
{
    if (!slot) return "当前分区表不支持 OTA";
    if (!file || fseek(file,0,SEEK_END) || (*length=ftell(file))<=0 || *length>slot->size)
        return "文件大小不适用";
    rewind(file);
    esp_image_header_t header;
    if (fread(&header,1,sizeof header,file)!=sizeof header || header.magic!=ESP_IMAGE_HEADER_MAGIC ||
        header.chip_id!=CONFIG_IDF_FIRMWARE_CHIP_ID ||
        fseek(file,sizeof(esp_image_segment_header_t),SEEK_CUR) ||
        fread(desc,1,sizeof *desc,file)!=sizeof *desc || desc->magic_word!=ESP_APP_DESC_MAGIC_WORD ||
        strncmp(desc->project_name,esp_app_get_description()->project_name,sizeof desc->project_name))
        return "请选择本机应用更新包";
    rewind(file);
    return NULL;
}
void update_select(const char *path)
{
    snprintf(selected,sizeof selected,"%s",path);
    const char *leaf=strrchr(path,'/');
    snprintf(state.name,sizeof state.name,"%s",leaf?leaf+1:path);
    FILE *f=fopen(selected,"rb");
    long length;esp_app_desc_t desc;
    const char *err=inspect(f,esp_ota_get_next_update_partition(NULL),&length,&desc);
    if (f) fclose(f);
    snprintf(state.version,sizeof state.version,"%.*s",err?0:32,err?"":desc.version);
    progress(err?UPDATE_INVALID:UPDATE_READY,0,err?err:"回车确认更新");
}
static void writer(void *unused)
{
    const esp_partition_t *slot=esp_ota_get_next_update_partition(NULL);
    FILE *f=fopen(selected,"rb");
    long length=0;esp_app_desc_t desc;
    const char *error=inspect(f,slot,&length,&desc);
    if (!error && strncmp(state.version,desc.version,sizeof desc.version)) error="文件已变化，请重新选择";
    esp_ota_handle_t handle=0;
    bool opened=false;
    size_t capacity=4096;
    uint8_t *buf=NULL;
    if (!error) {
        buf=malloc(capacity);
        if (!buf) {capacity=512;buf=malloc(capacity);}
        if (!buf) error="更新缓冲内存不足";
    }
    if (!error) {
        opened=esp_ota_begin(slot,OTA_WITH_SEQUENTIAL_WRITES,&handle)==ESP_OK;
        if (!opened) error="备用分区打开失败";
    }
    long written=0;
    while (!error && written<length) {
        size_t want=(size_t)(length-written)>capacity?capacity:(size_t)(length-written);
        if (fread(buf,1,want,f)!=want) error="TF 卡读取失败";
        else if (esp_ota_write(handle,buf,want)!=ESP_OK) error="固件写入失败";
        else {written+=want;progress(UPDATE_WRITING,(uint64_t)written*100/length,"正在写入备用分区");}
    }
    free(buf);
    if (f) fclose(f);
    if (opened) {
        if (error) esp_ota_abort(handle);
        else if (esp_ota_end(handle)!=ESP_OK) error="固件完整性校验失败";
        else if (esp_ota_set_boot_partition(slot)!=ESP_OK) error="启动分区设置失败";
    }
    progress(error?UPDATE_FAILED:UPDATE_DONE,error?0:100,error?error:"更新就绪，回车重启");
    vTaskDelete(NULL);
}
void update_start(void)
{
    if (state.state!=UPDATE_READY) return;
    progress(UPDATE_WRITING,0,"正在准备备用分区");
    if (xTaskCreate(writer,"sd_update",6144,NULL,3,NULL)!=pdPASS) progress(UPDATE_FAILED,0,"更新任务启动失败");
}
void update_status(UpdateStatus *out)
{
    portENTER_CRITICAL(&lock);*out=state;portEXIT_CRITICAL(&lock);
}
bool update_confirm_boot(void)
{
    esp_ota_img_states_t s;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(),&s)==ESP_OK && s==ESP_OTA_IMG_PENDING_VERIFY){
        esp_ota_mark_app_valid_cancel_rollback();
        return true;
    }
    return false;
}
