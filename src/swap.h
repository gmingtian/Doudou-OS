#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
enum {SWAP_NAMES, SWAP_INDEX, SWAP_LYRICS, SWAP_QUEUE_A, SWAP_QUEUE_B, SWAP_RADIO, SWAP_REGIONS, SWAP_STREAM=SWAP_REGIONS};
enum {SWAP_STREAM_SIZE=128*1024};
typedef struct {uint32_t reads,writes,disk_kib,resident_kib;} SwapStats;
bool swap_compact(void);
bool swap_read(unsigned region,uint32_t offset,void *data,size_t size);
bool swap_write(unsigned region,uint32_t offset,const void *data,size_t size);
void swap_stats(SwapStats *out);
#ifdef __cplusplus
}
#endif
