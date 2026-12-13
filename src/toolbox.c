#include "toolbox.h"
#include "locale_ui.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct { unsigned page; const char *name; } tools[TOOL_COUNT]={
    {CALCULATOR,"计算器"}, {IR_REMOTE,"万能遥控器"}, {LEVEL,"电子水平仪"},
    {POMODORO,"番茄钟"}, {TIMERS,"秒表 / 倒计时"}
};
unsigned toolbox_page(unsigned index) {return tools[index%TOOL_COUNT].page;}
const char *toolbox_name(unsigned index) {return tools[index%TOOL_COUNT].name;}

static char expression[64],answer[32];
static bool evaluated;
typedef struct { const char *p; bool ok; } Parser;
static double sum(Parser *p,unsigned depth);
static double operand(Parser *p,unsigned depth)
{
    if (depth>=12) {p->ok=false;return 0;}
    if (*p->p=='+' || *p->p=='-') {
        char sign=*p->p++;
        double value=operand(p,depth+1);
        return sign=='-'?-value:value;
    }
    if (*p->p=='(') {
        ++p->p;
        double value=sum(p,depth+1);
        if (*p->p==')') ++p->p;else p->ok=false;
        return value;
    }
    if (!isdigit((unsigned char)*p->p) && *p->p!='.') {p->ok=false;return 0;}
    char *end;
    double value=strtod(p->p,&end);
    if (end==p->p || !isfinite(value)) p->ok=false;
    p->p=end;return value;
}
static double product(Parser *p,unsigned depth)
{
    double v=operand(p,depth);
    while (p->ok && (*p->p=='*' || *p->p=='/')) {
        char op=*p->p++;
        double rhs=operand(p,depth);
        if (op=='*') v*=rhs;
        else if (rhs!=0) v/=rhs;
        else p->ok=false;
        if (!isfinite(v)) p->ok=false;
    }
    return v;
}
static double sum(Parser *p,unsigned depth)
{
    double v=product(p,depth);
    while (p->ok && (*p->p=='+' || *p->p=='-')) {
        char op=*p->p++;
        double rhs=product(p,depth);
        v+=op=='+'?rhs:-rhs;
        if (!isfinite(v)) p->ok=false;
    }
    return v;
}
static void calculate(char k)
{
    size_t n=strlen(expression);
    if (k=='c' || k=='C') {expression[0]=answer[0]=0;evaluated=false;return;}
    if (k=='\b') {
        if (n) expression[n-1]=0;
        answer[0]=0;evaluated=false;return;
    }
    if (k=='\n' || k=='=') {
        if (!n) return;
        Parser p={expression,true};
        double value=sum(&p,0);
        evaluated=p.ok && !*p.p && isfinite(value);
        if (evaluated) snprintf(answer,sizeof answer,"%.12g",value==0?0:value);
        else snprintf(answer,sizeof answer,"算式有误");
        return;
    }
    if (k=='x' || k=='X') k='*';
    if (!isdigit((unsigned char)k) && !strchr("+-*/.()",k)) return;
    if (evaluated) {
        strcpy(expression,strchr("+-*/",k)?answer:"");
        n=strlen(expression);evaluated=false;
    }
    if (n+1<sizeof expression) {expression[n]=k;expression[n+1]=0;answer[0]=0;}
}

typedef struct { uint64_t elapsed,started; bool running; } Timer;
static Timer focus,stopwatch,countdown;
static bool rest,countdown_mode;
static unsigned rounds,countdown_seconds=300;
static char edit_digits[7];
static bool editing;
static uint64_t elapsed(const Timer *t,uint64_t now)
{
    return t->elapsed+(t->running?now-t->started:0);
}
static void toggle(Timer *t,uint64_t now)
{
    if (t->running) t->elapsed=elapsed(t,now);
    else t->started=now;
    t->running=!t->running;
}
static uint64_t focus_length(void) {return (rest?5ULL:25ULL)*60000;}

const char *tool_tick(uint64_t now)
{
    bool phase_done=focus.running && elapsed(&focus,now)>=focus_length();
    bool count_done=countdown.running && elapsed(&countdown,now)>=countdown_seconds*1000ULL;
    if (phase_done) {
        if (!rest) ++rounds;
        rest=!rest;focus=(Timer){0};
    }
    if (count_done) countdown=(Timer){.elapsed=countdown_seconds*1000ULL};
    if (phase_done && count_done) return "番茄钟和倒计时已到";
    if (phase_done) return rest?"专注完成，可以休息了":"休息结束，可以开始专注";
    return count_done?"倒计时已到":NULL;
}
static unsigned edited_seconds(void)
{
    unsigned value=(unsigned)strtoul(edit_digits,NULL,10);
    unsigned hours=value/10000,minutes=value/100%100,seconds=value%100;
    return minutes<60 && seconds<60?hours*3600+minutes*60+seconds:0;
}
void tool_key(unsigned page,char k,uint64_t now)
{
    if (page==CALCULATOR) {calculate(k);return;}
    if (page==POMODORO) {
        if (k=='\n' || k==' ') toggle(&focus,now);
        if (k=='r') focus=(Timer){0};
        return;
    }
    if (page!=TIMERS) return;
    if (editing) {
        size_t n=strlen(edit_digits);
        if (k>='0' && k<='9' && n+1<sizeof edit_digits) {
            edit_digits[n]=k;edit_digits[n+1]=0;
        } else if (k=='\b' && n) edit_digits[n-1]=0;
        else if (k=='\n' && edited_seconds()) {
            countdown_seconds=edited_seconds();countdown=(Timer){0};editing=false;
        } else if (k=='\t' || k=='`') editing=false;
        return;
    }
    if (k=='\t') {countdown_mode=!countdown_mode;return;}
    Timer *active=countdown_mode?&countdown:&stopwatch;
    if (k=='r') *active=(Timer){0};
    if (k=='d' && countdown_mode && !countdown.running) {edit_digits[0]=0;editing=true;}
    if (k=='\n' || k==' ') {
        if (countdown_mode && active->elapsed>=countdown_seconds*1000ULL) *active=(Timer){0};
        toggle(active,now);
    }
}
bool tool_editing(void) {return editing;}
static void duration(char *out,size_t cap,uint64_t ms,bool fractional)
{
    unsigned long long seconds=ms/1000;
    if (fractional) snprintf(out,cap,"%02llu:%02u:%02u.%u",seconds/3600,(unsigned)(seconds/60%60),(unsigned)(seconds%60),(unsigned)(ms/100%10));
    else if (seconds>=3600) snprintf(out,cap,"%02llu:%02u:%02u",seconds/3600,(unsigned)(seconds/60%60),(unsigned)(seconds%60));
    else snprintf(out,cap,"%02u:%02u",(unsigned)(seconds/60),(unsigned)(seconds%60));
}
void tool_view(PlayerView *v,uint64_t now)
{
    if (v->page==CALCULATOR) {
        snprintf(v->location,sizeof v->location,"%s",expression);
        snprintf(v->filename,sizeof v->filename,"%s",ui_tr(answer));
        return;
    }
    if (v->page!=POMODORO && v->page!=TIMERS) return;
    bool pomo=v->page==POMODORO,watch=!pomo && !countdown_mode;
    const Timer *t=pomo?&focus:watch?&stopwatch:&countdown;
    uint64_t current=elapsed(t,now),limit=pomo?focus_length():countdown_seconds*1000ULL;
    uint64_t remaining=current<limit?limit-current:0;
    duration(v->filename,sizeof v->filename,watch?current:remaining+999,watch);
    v->row_selected=pomo?rounds:0;
    v->row_total=pomo?(rest?5:25):watch?0:countdown_seconds;
    v->hint=t->running?"运行中":current?(!watch && !remaining?"已结束":"已暂停"):"就绪";
    v->progress=watch?0:(int)(1000*(limit-remaining)/limit);
    snprintf(v->location,sizeof v->location,"%s",pomo?(rest?ui_tr("休息"):ui_tr("专注")):watch?ui_tr("秒表"):ui_tr("倒计时"));
    if (!pomo && editing) {
        snprintf(v->location,sizeof v->location,ui_tr("设置倒计时"));
        unsigned val=(unsigned)strtoul(edit_digits,NULL,10);
        snprintf(v->filename,sizeof v->filename,"%02u:%02u:%02u",val/10000,val/100%100,val%100);
        v->hint=edited_seconds()?ui_tr("回车保存"):ui_tr("时 分 秒");
    }
    v->row_count=!pomo && editing?2:watch?1:0;
}
