#include "utilities.h"
#include "locale_ui.h"
#include "driver/rmt_tx.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {XIAOMI,GREE_A,GREE_B,PROFILES};
enum {MAX_BUTTONS=128,MAX_SYMBOLS=640};
static const char *const brands[]={"小米电视 · 红外","格力空调 YAW1F","格力空调 YBOFB"};
// Xiaomi TV raw captures, Flipper-IRDB TVs/Xiaomi/Xiaomi_TV.ir (CC0).
// Each 38 kHz frame has ten symbols with four possible space lengths.
static const struct {const char *label;uint32_t symbols;unsigned gap;} mi_keys[]={
    {"电源",0x3cccf,10765},{"音量 +",0x860e0,13118},{"音量 -",0x860f1,12528},
    {"确认",0x860d3,12529},{"返回",0x86079,12528},{"菜单",0x8604a,13117},
    {"向上",0x8605b,13998},{"向下",0x86068,13116},{"向左",0x860b5,12528},{"向右",0x860c2,13117},
};
enum {COOL_ON,HEAT_ON,POWER_OFF,TEMP_UP,TEMP_DOWN,FAN_SPEED,SWING,DRY_ON};
static const char *const ac_keys[]={"制冷开机","制热开机","关机","升温 1°C","降温 1°C","切换风速","切换扫风","除湿开机"};
typedef struct {unsigned mode,temp,fan;bool power,swing;} AcState;
static AcState air[2]={{.mode=1,.temp=26},{.mode=1,.temp=26}};
typedef struct {long pos;char name[48];} Button;
static Button *buttons;
static unsigned button_count,profile,key;
static FILE *source;
static char remote_name[72];
static atomic_int tx_state;
typedef struct {
    rmt_symbol_word_t symbols[MAX_SYMBOLS];
    unsigned halves,total_us,hz;
    float duty;
} Signal;

void remote_close(void) {
    if (source) fclose(source);
    free(buttons);source=NULL;buttons=NULL;button_count=0;
    profile=key=0;
}

// Read metadata without keeping long RAW pulse lists in the menu.
static bool line(FILE *f,char *s,size_t n) {
    if (!fgets(s,n,f)) return false;
    if (!strchr(s,'\n')) {
        int c;
        while ((c=fgetc(f))!=EOF && c!='\n') {}
    }
    s[strcspn(s,"\r\n")]=0;
    return true;
}
const char *remote_load(const char *path) {
    FILE *f=fopen(path,"rb");
    if (!f) return "码库打开失败";
    char s[128];
    if (!line(f,s,sizeof s) || strcmp(s,"Filetype: IR signals file") ||
        !line(f,s,sizeof s) || strcmp(s,"Version: 1")) {fclose(f);return "不是有效的 .ir 码库";}
    Button *list=NULL;
    unsigned count=0;
    while (line(f,s,sizeof s)) {
        if (strncmp(s,"name: ",6) || !s[6]) continue;
        if (count==MAX_BUTTONS) {free(list);fclose(f);return "每个码库最多 128 键";}
        if (count%8==0) {
            Button *next=realloc(list,(count+8)*sizeof(*list));
            if (!next) {free(list);fclose(f);return "码库内存不足";}
            list=next;
        }
        snprintf(list[count].name,sizeof list[count].name,"%.47s",s+6);
        list[count++].pos=ftell(f);
    }
    if (!count || ferror(f)) {free(list);fclose(f);return "码库读取失败或为空";}
    remote_close();source=f;buttons=list;button_count=count;profile=PROFILES;
    const char *leaf=strrchr(path,'/');
    snprintf(remote_name,sizeof remote_name,"%s",leaf?leaf+1:path);
    return NULL;
}

static unsigned next(unsigned current,unsigned count,int step) {
    return (current+(step>0?1:count-1))%count;
}
void remote_select_profile(int step) {
    profile=next(profile,PROFILES+(source!=NULL),step);key=0;
    if (atomic_load(&tx_state)!=1) atomic_store(&tx_state,0);
}
static unsigned key_count(void) {
    if (profile==XIAOMI) return sizeof mi_keys/sizeof *mi_keys;
    if (profile==GREE_A || profile==GREE_B) return sizeof ac_keys/sizeof *ac_keys;
    return button_count;
}
void remote_select_key(int step) {
    key=next(key,key_count(),step);
    if (atomic_load(&tx_state)!=1) atomic_store(&tx_state,0);
}
static bool pulse(Signal *s,bool mark,unsigned us) {
    if (!us || us>1000000-s->total_us) return false;
    s->total_us+=us;
    while (us) {
        if (s->halves==2*MAX_SYMBOLS) return false;
        unsigned part=us>32767?32767:us;
        rmt_symbol_word_t *sym=&s->symbols[s->halves/2];
        if (s->halves++%2) {sym->level1=mark;sym->duration1=part;}
        else {sym->level0=mark;sym->duration0=part;}
        us-=part;
    }
    return true;
}
static bool encode(Signal *s,const char *protocol,unsigned addr,unsigned cmd) {
    bool samsung=!strcmp(protocol,"Samsung32"), ext=!strcmp(protocol,"NECext");
    unsigned bits=!strcmp(protocol,"SIRC")?12:!strcmp(protocol,"SIRC15")?15:!strcmp(protocol,"SIRC20")?20:0;
    if (bits) {
        if (cmd>=128 || addr>=(1u<<(bits-7))) return false;
        s->hz=40000;
        for (int frame=0;frame<3;frame++) {
            unsigned start=s->total_us;
            pulse(s,true,2400);pulse(s,false,600);
            unsigned data=(addr<<7)|cmd;
            for (unsigned i=0;i<bits;i++) {pulse(s,true,(data>>i&1)?1200:600);pulse(s,false,600);}
            if (frame!=2) pulse(s,false,45000-(s->total_us-start));
        }
        return true;
    }
    if (!samsung && !ext && strcmp(protocol,"NEC")) return false;
    if (addr>(ext?65535:255) || cmd>(ext?65535:255)) return false;
    uint32_t data;
    if (ext) data=addr|((uint32_t)cmd<<16);
    else data=addr|((samsung?addr:255-addr)<<8)|(cmd<<16)|((uint32_t)(255-cmd)<<24);
    pulse(s,true,samsung?4500:9000);pulse(s,false,4500);
    for (unsigned i=0;i<32;i++) {pulse(s,true,560);pulse(s,false,(data>>i&1)?1690:560);}
    pulse(s,true,560);pulse(s,false,560);
    return true;
}
static void mi_signal(Signal *s,unsigned button) {
    unsigned frames=button==0?18:3;
    uint32_t value=mi_keys[button].symbols;
    for (unsigned f=0;f<frames;f++) {
        pulse(s,true,987);pulse(s,false,607);
        for (int shift=18;shift>=0;shift-=2) {
            pulse(s,true,587);pulse(s,false,589+294*((value>>shift)&3));
        }
        pulse(s,true,587);pulse(s,false,mi_keys[button].gap);
    }
}

static AcState ac_command(AcState a,unsigned command) {
    switch (command) {
    case COOL_ON:a.power=true;a.mode=1;break;
    case HEAT_ON:a.power=true;a.mode=4;break;
    case DRY_ON:a.power=true;a.mode=2;a.fan=1;break;
    case POWER_OFF:a.power=false;break;
    case TEMP_UP:if (a.temp<30) a.temp++;break;
    case TEMP_DOWN:if (a.temp>16) a.temp--;break;
    case FAN_SPEED:if (a.mode!=2) a.fan=(a.fan+1)%4;break;
    case SWING:a.swing=!a.swing;break;
    }
    return a;
}

// Gree two-block state format (IRremoteESP8266 Gree/Kelvinator protocol notes).
static void gree_signal(Signal *s,const AcState *a,bool model_a) {
    uint8_t state[8]={a->mode|(a->power<<3)|(a->fan<<4)|(a->swing<<6),a->temp-16,
        0x20|(a->power && model_a?0x40:0),0x50,a->swing,0x20,0,0};
    unsigned sum=10;
    for (int i=0;i<7;i++) sum+=i<4?state[i]&15:state[i]>>4;
    state[7]=(sum&15)<<4;
    s->duty=.50f;
    pulse(s,true,9000);pulse(s,false,4500);
    for (int i=0;i<8;i++) {
        for (unsigned bit=0;bit<8;bit++) {
            pulse(s,true,620);pulse(s,false,(state[i]&(1u<<bit))?1600:540);
        }
        if (i==3) {
            for (int b=0;b<3;b++) {pulse(s,true,620);pulse(s,false,b==1?1600:540);}
            pulse(s,true,620);pulse(s,false,19980);
        }
    }
    pulse(s,true,620);pulse(s,false,19980);
}
static bool field32(const char *s,unsigned *value) {
    unsigned a,b,c,d;
    char extra;
    if (sscanf(s,"%2x %2x %2x %2x %c",&a,&b,&c,&d,&extra)!=4 || c || d) return false;
    *value=a|(b<<8);return true;
}

static bool read_raw(Signal *s) {
    bool mark=true;
    unsigned us=0;
    bool digits=false;
    for (;;) {
        int c=fgetc(source);
        if (c>='0' && c<='9') {
            if (us>100000) return false;
            us=us*10+c-'0';digits=true;continue;
        }
        if (digits) {
            if (!pulse(s,mark,us)) return false;
            us=0;digits=false;mark=!mark;
        }
        if (c==EOF || c=='\n') return s->halves && !ferror(source);
        if (!isspace(c)) return false;
    }
}

static bool from_file(Signal *s) {
    if (fseek(source,buttons[key].pos,SEEK_SET)) return false;
    char entry[128],type[12]="",protocol[20]="";
    unsigned addr=0,cmd=0;
    bool have_addr=false,have_cmd=false,raw_data=false;
    for (;;) {
        // Read the field name separately because a RAW data line may be many KiB.
        int c=fgetc(source);
        if (c==EOF || c=='#') break;
        if (c=='\n' || c=='\r') continue;
        size_t n=0;
        while (c!=EOF && c!=':' && c!='\n' && n+1<sizeof entry) {
            entry[n++]=(char)c;c=fgetc(source);
        }
        entry[n]=0;
        if (c!=':') return false;
        if (!strcmp(entry,"name")) break;
        if (!strcmp(entry,"data")) {
            if (strcmp(type,"raw") || raw_data || !read_raw(s)) return false;
            raw_data=true;continue;
        }
        char val[96];
        if (!line(source,val,sizeof val)) return false;
        char *v=val;while (*v==' ') v++;
        if (!strcmp(entry,"type")) snprintf(type,sizeof type,"%.11s",v);
        if (!strcmp(entry,"protocol")) snprintf(protocol,sizeof protocol,"%.19s",v);
        if (!strcmp(entry,"address")) have_addr=field32(v,&addr);
        if (!strcmp(entry,"command")) have_cmd=field32(v,&cmd);
        if (!strcmp(entry,"frequency")) s->hz=strtoul(v,NULL,10);
        if (!strcmp(entry,"duty_cycle")) s->duty=strtof(v,NULL);
    }
    if (!strcmp(type,"raw")) return raw_data && s->hz>=20000 && s->hz<=60000 && s->duty>0 && s->duty<=.5f;
    return !strcmp(type,"parsed") && have_addr && have_cmd && encode(s,protocol,addr,cmd);
}

static void transmit(void *arg) {
    Signal *s=arg;
    rmt_channel_handle_t tx=NULL;
    rmt_encoder_handle_t encoder=NULL;
    rmt_tx_channel_config_t cfg={.gpio_num=GPIO_NUM_44,.clk_src=RMT_CLK_SRC_DEFAULT,
        .resolution_hz=1000000,.mem_block_symbols=48,.trans_queue_depth=1};
    rmt_carrier_config_t carrier={.frequency_hz=s->hz,.duty_cycle=s->duty};
    rmt_copy_encoder_config_t copy={};
    rmt_transmit_config_t once={0};
    bool enabled=false;
    esp_err_t err=rmt_new_tx_channel(&cfg,&tx);
    if (err==ESP_OK) err=rmt_apply_carrier(tx,&carrier);
    if (err==ESP_OK) err=rmt_new_copy_encoder(&copy,&encoder);
    if (err==ESP_OK) {err=rmt_enable(tx);enabled=err==ESP_OK;}
    if (err==ESP_OK) err=rmt_transmit(tx,encoder,s->symbols,((s->halves+1)/2)*sizeof(s->symbols[0]),&once);
    if (err==ESP_OK) err=rmt_tx_wait_all_done(tx,-1);
    if (enabled) rmt_disable(tx);
    if (encoder) rmt_del_encoder(encoder);
    if (tx) rmt_del_channel(tx);
    free(s);atomic_store(&tx_state,err==ESP_OK?2:3);vTaskDelete(NULL);
}
const char *remote_send(void) {
    if (atomic_load(&tx_state)==1) return NULL;
    Signal *s=calloc(1,sizeof *s);
    if (!s) return "发射内存不足";
    s->duty=.33f;s->hz=38000;
    const bool ac=profile==GREE_A || profile==GREE_B;
    AcState next_state={0};
    bool ok=true;
    if (profile==PROFILES) ok=from_file(s);
    else if (profile==XIAOMI) mi_signal(s,key);
    else if (ac) {
        next_state=ac_command(air[profile-GREE_A],key);
        gree_signal(s,&next_state,profile==GREE_A);
    }
    if (!ok) {free(s);return "此按键编码不支持";}
    atomic_store(&tx_state,1);
    if (xTaskCreate(transmit,"ir_tx",3584,s,4,NULL)!=pdPASS) {
        atomic_store(&tx_state,0);free(s);return "发射内存不足";
    }
    if (ac) air[profile-GREE_A]=next_state;
    return NULL;
}
void remote_view(PlayerView *v) {
    bool custom=profile==PROFILES;
    snprintf(v->location,sizeof v->location,"%s",custom?remote_name:ui_tr(brands[profile]));
    bool ac=profile==GREE_A || profile==GREE_B;
    const char *label=custom?buttons[key].name:profile==XIAOMI?mi_keys[key].label:ac_keys[key];
    snprintf(v->filename,sizeof v->filename,"%s",custom?label:ui_tr(label));
    if (ac) {
        const AcState *a=&air[profile-GREE_A];
        const char *fan[]={"自动","低","中","高"};
        snprintf(v->rows[0],sizeof v->rows[0],ui_tr("%s %u°C %s风%s"),
            !a->power?ui_tr("关"):a->mode==1?ui_tr("制冷"):a->mode==4?ui_tr("制热"):ui_tr("除湿"),
            a->temp,ui_tr(fan[a->fan]),a->swing?ui_tr(" 扫风"):"");
    }
    v->row_total=key_count();v->row_selected=key;v->progress=atomic_load(&tx_state);
}
