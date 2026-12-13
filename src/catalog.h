#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
void catalog_reset(void);
bool catalog_add(const char *path);
size_t catalog_count(void);
bool catalog_sort(void);
bool catalog_find(const char *path,size_t *index);
bool catalog_name(size_t sorted,char *out,size_t capacity);
bool catalog_match_set(size_t row,size_t sorted);
bool catalog_match_get(size_t row,size_t *sorted);
