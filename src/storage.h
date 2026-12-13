#pragma once
#include <stdbool.h>
bool mount_sd(void);
unsigned storage_clock_khz(void);
void request_disk_mode(void);
void boot_disk_if_requested(void (*adjust_light)(int),void (*prefs)(bool));
