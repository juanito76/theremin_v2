#include "dns_server.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "lwip/sockets.h"

#define DNS_PORT            53
#define DNS_HEADER_LEN      12
#define DNS_ANSWER_LEN      16
#define DNS_MAX_PACKET_LEN  512
#define DNS_TYPE_A          1
#define DNS_TYPE_AAAA       28
#define DNS_TYPE_ANY        255
#define DNS_TASK_STACK      3072
#define DNS_TASK_PRIO       4

static const char *TAG = "dns_server";
static uint32_t s_ap_ip_net_order = 0U;
static TaskHandle_t s_dns_task = NULL;

static int parse_dns_question_end(const uint8_t *buf, int len, uint16_t *out_qtype)
{
    if (len < DNS_HEADER_LEN + 5) {
        return -1;
    }

    int pos = DNS_HEADER_LEN;
    while (pos < len) {
        uint8_t label_len = buf[pos];
        if (label_len == 0U) {
            pos++;
            break;
        }
        /* Rechazar punteros de compresión o etiquetas inválidas */
        if ((label_len & 0xC0U) != 0U) {
            return -1;
        }
        pos += 1 + (int)label_len;
        if (pos >= len) {
            return -1;
        }
    }

    /* Necesitamos 2 bytes de QTYPE + 2 bytes de QCLASS */
    if (pos + 4 > len) {
        return -1;
    }

    *out_qtype = (uint16_t)(((uint16_t)buf[pos] << 8) | buf[pos + 1]);
    return pos + 4;
}

static void dns_server_task(void *arg)
{
    (void)arg;

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sock < 0) {
        ESP_LOGE(TAG, "Error creando socket UDP DNS: errno %d", errno);
        s_dns_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(DNS_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };

    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "Error haciendo bind en puerto DNS %d: errno %d", DNS_PORT, errno);
        close(sock);
        s_dns_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "Servidor DNS de portal cautivo iniciado en UDP/%d (Core 0)", DNS_PORT);

    uint8_t rx_buf[DNS_MAX_PACKET_LEN];
    uint8_t tx_buf[DNS_MAX_PACKET_LEN + DNS_ANSWER_LEN];

    while (1) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int rx_len = recvfrom(sock, rx_buf, sizeof(rx_buf), 0,
                              (struct sockaddr *)&client_addr, &client_len);
        if (rx_len < DNS_HEADER_LEN) {
            continue;
        }

        /* Solo procesar consultas estándar (QR == 0) con al menos 1 pregunta */
        if ((rx_buf[2] & 0x80U) != 0U) {
            continue;
        }
        uint16_t qdcount = (uint16_t)(((uint16_t)rx_buf[4] << 8) | rx_buf[5]);
        if (qdcount == 0U) {
            continue;
        }

        uint16_t qtype = 0U;
        int q_end = parse_dns_question_end(rx_buf, rx_len, &qtype);
        if (q_end < 0 || q_end > DNS_MAX_PACKET_LEN) {
            continue;
        }

        memcpy(tx_buf, rx_buf, (size_t)q_end);

        /* QR=1, Opcode=0, AA=1, TC=0, copiar RD */
        tx_buf[2] = (uint8_t)(0x84U | (rx_buf[2] & 0x01U));
        /* RA=0, Z=0, RCODE=0 (NOERROR) */
        tx_buf[3] = 0x00U;
        /* QDCOUNT = 1 */
        tx_buf[4] = 0x00U;
        tx_buf[5] = 0x01U;
        /* NSCOUNT = 0, ARCOUNT = 0 */
        tx_buf[8] = 0x00U;
        tx_buf[9] = 0x00U;
        tx_buf[10] = 0x00U;
        tx_buf[11] = 0x00U;

        int tx_len = q_end;

        if (qtype == DNS_TYPE_A || qtype == DNS_TYPE_ANY) {
            /* ANCOUNT = 1 */
            tx_buf[6] = 0x00U;
            tx_buf[7] = 0x01U;

            uint8_t *ans = tx_buf + q_end;
            ans[0] = 0xC0U; /* Puntero al QNAME en offset 12 */
            ans[1] = 0x0CU;
            ans[2] = 0x00U; /* Tipo A */
            ans[3] = 0x01U;
            ans[4] = 0x00U; /* Clase IN */
            ans[5] = 0x01U;
            ans[6] = 0x00U; /* TTL = 60 s */
            ans[7] = 0x00U;
            ans[8] = 0x00U;
            ans[9] = 0x3CU;
            ans[10] = 0x00U; /* RDLENGTH = 4 */
            ans[11] = 0x04U;
            memcpy(ans + 12, &s_ap_ip_net_order, 4);
            tx_len += DNS_ANSWER_LEN;
        } else if (qtype == DNS_TYPE_AAAA) {
            /* Responder NODATA para que los clientes pasen inmediatamente a IPv4 */
            tx_buf[6] = 0x00U;
            tx_buf[7] = 0x00U;
        } else {
            tx_buf[6] = 0x00U;
            tx_buf[7] = 0x00U;
        }

        sendto(sock, tx_buf, (size_t)tx_len, 0,
               (struct sockaddr *)&client_addr, client_len);
    }
}

esp_err_t dns_server_start(uint32_t ap_ip_net_order)
{
    if (ap_ip_net_order == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_dns_task != NULL) {
        return ESP_OK;
    }

    s_ap_ip_net_order = ap_ip_net_order;
    BaseType_t ok = xTaskCreatePinnedToCore(dns_server_task,
                                            "dns_server",
                                            DNS_TASK_STACK,
                                            NULL,
                                            DNS_TASK_PRIO,
                                            &s_dns_task,
                                            0);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
