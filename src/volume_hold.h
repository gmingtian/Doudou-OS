#pragma once
#include "interface.h"

typedef struct {
    char key;
    bool repeated;
    uint32_t since;
} VolumeHold;

static inline char volume_large_step(char key)
{
    return key=='-'?KEY_VOLUME_DOWN_10:KEY_VOLUME_UP_10;
}

static inline char volume_hold_event(VolumeHold *hold,char key,bool pressed,uint32_t now)
{
    if (pressed) {
        if (hold->key!=key) {
            hold->key=key;
            hold->since=now;
            hold->repeated=false;
        }
        return 0;
    }
    if (hold->key!=key) return 0;
    hold->key=0;
    if (hold->repeated) return 0;
    return now-hold->since>=500?volume_large_step(key):key;
}

static inline char volume_hold_poll(VolumeHold *hold,uint32_t now)
{
    if (!hold->key || now-hold->since<(hold->repeated?350u:500u)) return 0;
    hold->since=now;
    hold->repeated=true;
    return volume_large_step(hold->key);
}
