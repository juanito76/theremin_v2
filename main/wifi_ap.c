#include "wifi_ap.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "sdkconfig.h"

#define FALLBACK_AP_PASSWORD "theremin1234"

static const char *TAG = "wifi_ap";
static esp_netif_t *s_ap_netif = NULL;

static void wifi_event_handler(void *arg,
                               esp_event_base_t event_base,
                               int32_t event_id,
                               void *event_data)
{
    (void)arg;
    if (event_base != WIFI_EVENT) {
        return;
    }

    if (event_id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *evt = (wifi_event_ap_staconnected_t *)event_data;
        ESP_LOGI(TAG, "Cliente conectado: " MACSTR ", AID=%d", MAC2STR(evt->mac), evt->aid);
    } else if (event_id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *evt = (wifi_event_ap_stadisconnected_t *)event_data;
        ESP_LOGI(TAG, "Cliente desconectado: " MACSTR ", AID=%d", MAC2STR(evt->mac), evt->aid);
    }
}

esp_err_t wifi_ap_init(void)
{
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK) {
        return err;
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    s_ap_netif = esp_netif_create_default_wifi_ap();
    if (s_ap_netif == NULL) {
        return ESP_FAIL;
    }

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_cfg);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_event_handler_instance_register(WIFI_EVENT,
                                              ESP_EVENT_ANY_ID,
                                              &wifi_event_handler,
                                              NULL,
                                              NULL);
    if (err != ESP_OK) {
        return err;
    }

    const char *ssid = CONFIG_THEREMIN_WIFI_SSID;
    const char *password = CONFIG_THEREMIN_WIFI_PASSWORD;
    if (strlen(password) < 8) {
        ESP_LOGW(TAG, "Contraseña WPA2 demasiado corta (<8 caracteres); usando contraseña por defecto");
        password = FALLBACK_AP_PASSWORD;
    }

    wifi_config_t wifi_cfg = { 0 };
    strncpy((char *)wifi_cfg.ap.ssid, ssid, sizeof(wifi_cfg.ap.ssid) - 1);
    wifi_cfg.ap.ssid_len = (uint8_t)strlen((const char *)wifi_cfg.ap.ssid);
    strncpy((char *)wifi_cfg.ap.password, password, sizeof(wifi_cfg.ap.password) - 1);
    wifi_cfg.ap.channel = (uint8_t)CONFIG_THEREMIN_WIFI_CHANNEL;
    wifi_cfg.ap.max_connection = (uint8_t)CONFIG_THEREMIN_WIFI_MAX_CONN;
    wifi_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_cfg.ap.pmf_cfg.required = false;

    err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_wifi_set_config(WIFI_IF_AP, &wifi_cfg);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_wifi_start();
    if (err != ESP_OK) {
        return err;
    }

    /* Limitar potencia TX para reducir ruido RF acoplado en el raíl de 3.3 V */
    esp_err_t tx_err = esp_wifi_set_max_tx_power((int8_t)CONFIG_THEREMIN_WIFI_TX_POWER_QDBM);
    if (tx_err != ESP_OK) {
        ESP_LOGW(TAG, "No se pudo ajustar potencia TX Wi-Fi: %s", esp_err_to_name(tx_err));
    }

    esp_netif_ip_info_t ip_info = { 0 };
    esp_netif_get_ip_info(s_ap_netif, &ip_info);
    ESP_LOGI(TAG, "SoftAP activo | SSID: \"%s\" | IP: " IPSTR " | Canal: %d | TX max: %.2f dBm",
             (const char *)wifi_cfg.ap.ssid,
             IP2STR(&ip_info.ip),
             wifi_cfg.ap.channel,
             (float)CONFIG_THEREMIN_WIFI_TX_POWER_QDBM / 4.0f);

    return ESP_OK;
}

int wifi_ap_get_client_count(void)
{
    wifi_sta_list_t sta_list = { 0 };
    if (esp_wifi_ap_get_sta_list(&sta_list) != ESP_OK) {
        return 0;
    }
    return sta_list.num;
}

uint32_t wifi_ap_get_ip_addr(void)
{
    if (s_ap_netif == NULL) {
        return 0U;
    }
    esp_netif_ip_info_t ip_info = { 0 };
    if (esp_netif_get_ip_info(s_ap_netif, &ip_info) != ESP_OK) {
        return 0U;
    }
    return ip_info.ip.addr;
}
