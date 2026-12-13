#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifndef TRANSFER_ROOT
#define TRANSFER_ROOT "/sd"
#endif
#define TRANSFER_PATH 512

bool transfer_valid_path(const char *path,bool allow_root);
int transfer_check_parent(char *path);
int transfer_make_dir(char *path);
int transfer_delete(char *path,bool *changed);
int transfer_relocate(char *src,char *dst,bool copy);
