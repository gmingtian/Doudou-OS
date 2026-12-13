#pragma once
#include <stdbool.h>
enum {UPDATE_INVALID,UPDATE_READY,UPDATE_WRITING,UPDATE_DONE,UPDATE_FAILED};
typedef struct {
    unsigned state,percent;
    char name[120],version[33];
    const char *message;
} UpdateStatus;
void update_select(const char *path);
void update_start(void);
void update_status(UpdateStatus *out);
bool update_confirm_boot(void);
