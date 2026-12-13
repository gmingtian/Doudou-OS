#pragma once
#include <stdbool.h>
#include <stdint.h>

// Two independent, bounded histories. Entries are paths relative to Music,
// or station URLs with the corresponding display name.
enum {RECENT_LIMIT=20};
typedef struct {char source[504],name[96];} RecentItem;
void recent_init(void);
unsigned recent_count(bool radio);
bool recent_add(bool radio,const char *source,const char *name);
bool recent_get(bool radio,unsigned index,RecentItem *out);
