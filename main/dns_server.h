#ifndef THEREMIN_DNS_SERVER_H
#define THEREMIN_DNS_SERVER_H

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Inicia un servidor DNS mínimo en el puerto UDP 53 que resuelve cualquier
 * consulta tipo A a la dirección IPv4 del SoftAP (portal cautivo).
 *
 * @param ap_ip_net_order Dirección IPv4 del SoftAP en orden de red (network byte order).
 */
esp_err_t dns_server_start(uint32_t ap_ip_net_order);

#ifdef __cplusplus
}
#endif

#endif /* THEREMIN_DNS_SERVER_H */
