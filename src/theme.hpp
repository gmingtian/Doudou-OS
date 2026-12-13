#pragma once
#include <stdint.h>
struct Palette {const char *name;uint32_t accent,selection;};
static constexpr Palette palettes[]={
    {"磷光绿",0x78e8ac,0x28544c},{"琥珀橙",0xffbf69,0x59442c},
    {"冰蓝",0x75d9ff,0x254c62},{"淡紫",0xd9a5ff,0x4d395f}};
