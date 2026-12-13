#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define NETWORK_ROWS 12
typedef struct {
    char ssid[33];
    bool secured, supported;
    int8_t rssi;
} NetworkAP;
typedef struct {
    NetworkAP aps[NETWORK_ROWS];
    unsigned count;
    bool online, scanning, joining, synced;
    char ssid[33], ip[16], ap_password[13];
    bool hotspot;
    const char *status;
} NetworkState;

void network_init(void);
bool network_has_saved(void);
bool network_enable(bool enabled);
bool network_start_radio(void);
bool network_enabled(void);
bool clock_set_local(const char *digits);
void network_transfer_power(bool active);
void network_read(NetworkState *out);
bool network_hotspot(void);
bool network_scan(void);
bool network_join(const NetworkAP *ap, const char *password);
void network_clock(char *out, unsigned size, bool full);
#ifdef __cplusplus
}
#endif
