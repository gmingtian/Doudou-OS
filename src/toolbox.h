#pragma once
#include "interface.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { TOOL_COUNT = 5 };
unsigned toolbox_page(unsigned index);
const char *toolbox_name(unsigned index);
bool tool_editing(void);
void tool_key(unsigned page, char key, uint64_t now_ms);
void tool_view(PlayerView *view, uint64_t now_ms);
const char *tool_tick(uint64_t now_ms);
#ifdef __cplusplus
}
#endif
