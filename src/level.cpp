#include <M5Unified.h>
#include "utilities.h"
#include <cmath>

namespace {
float angle_x,angle_y,zero_x,zero_y;
unsigned readings;
TickType_t last_sample;
bool relative;
bool fresh() {return readings && xTaskGetTickCount()-last_sample<pdMS_TO_TICKS(600);}
}
void level_reset() {zero_x=zero_y=0;relative=false;}
void level_enter() {readings=0;level_reset();level_sample();}
void level_sample() {
    float x,y,z;
    if (!M5.Imu.isEnabled() || !M5.Imu.getAccel(&x,&y,&z)) return;
    float magnitude=x*x+y*y+z*z;
    if (!(magnitude>.35f && magnitude<2.25f)) return;
    constexpr float degrees=57.2957795f;
    float ax=std::atan2(x,std::hypot(y,z))*degrees;
    float ay=std::atan2(y,std::hypot(x,z))*degrees;
    if (!fresh()) {angle_x=ax;angle_y=ay;}
    else {angle_x+=.28f*(ax-angle_x);angle_y+=.28f*(ay-angle_y);}
    readings++;last_sample=xTaskGetTickCount();
}
bool level_zero() {
    if (!fresh()) return false;
    zero_x=angle_x;zero_y=angle_y;relative=true;return true;
}
void level_view(PlayerView *v) {
    v->level_valid=fresh();v->level_relative=relative;
    v->tilt_x=std::lround((angle_x-zero_x)*10);
    v->tilt_y=std::lround((angle_y-zero_y)*10);
    v->level_samples=readings;
}
