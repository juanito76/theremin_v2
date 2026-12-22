#ifndef THEREMIN_WIFI_AP_H
#define THEREMIN_WIFI_AP_H

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t wifi_ap_init(void);
int wifi_ap_get_client_count(void);
uint32_t wifi_ap_get_ip_addr(void);

#ifdef __cplusplus
}
#endif

#endif /* THEREMIN_WIFI_AP_H */
