#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
bool ui_english(void);
void ui_set_english(bool enabled);
const char *ui_tr(const char *text);
#ifdef __cplusplus
}
#endif
