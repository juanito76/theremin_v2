#include "web_server.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"

#include "app_config.h"
#include "wifi_ap.h"

#define MAX_CONFIG_BODY_LEN 1024

extern const char index_html_start[] asm("_binary_index_html_start");

static const char *TAG = "web_server";
static theremin_synth_t *s_synth = NULL;

static void apply_synth_config(const theremin_config_t *cfg)
{
    if (s_synth == NULL || cfg == NULL) {
        return;
    }
    synth_set_muted(s_synth, cfg->muted);
    synth_set_volume(s_synth, cfg->volume_percent);
    synth_set_waveform(s_synth, cfg->waveform);
}

static esp_err_t send_json_obj(httpd_req_t *req, cJSON *root)
{
    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json_str == NULL) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, json_str);
    cJSON_free(json_str);
    return err;
}

static esp_err_t send_config_json(httpd_req_t *req, const theremin_config_t *cfg)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    cJSON_AddBoolToObject(root, "muted", cfg->muted);
    cJSON_AddNumberToObject(root, "volume_percent", cfg->volume_percent);
    cJSON_AddNumberToObject(root, "waveform", (int)cfg->waveform);
    cJSON_AddNumberToObject(root, "freq_min_hz", cfg->freq_min_hz);
    cJSON_AddNumberToObject(root, "freq_max_hz", cfg->freq_max_hz);
    cJSON_AddBoolToObject(root, "exp_mapping", cfg->exp_mapping);
    cJSON_AddNumberToObject(root, "adc_min", cfg->adc_min);
    cJSON_AddNumberToObject(root, "adc_max", cfg->adc_max);
    cJSON_AddBoolToObject(root, "invert_pitch", cfg->invert_pitch);
    cJSON_AddNumberToObject(root, "ema_alpha", cfg->ema_alpha);
    cJSON_AddNumberToObject(root, "adc_oversample", cfg->adc_oversample);
    cJSON_AddNumberToObject(root, "poll_period_ms", cfg->poll_period_ms);

    return send_json_obj(req, root);
}

static esp_err_t root_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, index_html_start, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t status_get_handler(httpd_req_t *req)
{
    theremin_telemetry_t telem;
    app_telemetry_get(&telem);

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    cJSON_AddNumberToObject(root, "adc_raw", telem.adc_raw);
    cJSON_AddNumberToObject(root, "adc_ema", telem.adc_ema);
    cJSON_AddNumberToObject(root, "adc_mv", telem.adc_mv);
    cJSON_AddBoolToObject(root, "adc_calibrated", telem.adc_calibrated);
    cJSON_AddNumberToObject(root, "adc_norm", telem.adc_norm);
    cJSON_AddNumberToObject(root, "freq_hz", telem.freq_hz);
    cJSON_AddNumberToObject(root, "wifi_clients", wifi_ap_get_client_count());

    return send_json_obj(req, root);
}

static esp_err_t config_get_handler(httpd_req_t *req)
{
    theremin_config_t cfg;
    app_config_get(&cfg);
    return send_config_json(req, &cfg);
}

static esp_err_t config_post_handler(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > MAX_CONFIG_BODY_LEN) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json; charset=utf-8");
        return httpd_resp_sendstr(req, "{\"error\":\"invalid_body_length\"}");
    }

    char body[MAX_CONFIG_BODY_LEN + 1];
    int received = 0;
    while (received < req->content_len) {
        int r = httpd_req_recv(req, body + received, (size_t)(req->content_len - received));
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_set_type(req, "application/json; charset=utf-8");
            return httpd_resp_sendstr(req, "{\"error\":\"read_failed\"}");
        }
        received += r;
    }
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (root == NULL || !cJSON_IsObject(root)) {
        if (root != NULL) {
            cJSON_Delete(root);
        }
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json; charset=utf-8");
        return httpd_resp_sendstr(req, "{\"error\":\"invalid_json\"}");
    }

    theremin_config_t cfg;
    app_config_get(&cfg);

    const cJSON *item;
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "muted")) != NULL && cJSON_IsBool(item)) {
        cfg.muted = cJSON_IsTrue(item);
    }
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "volume_percent")) != NULL && cJSON_IsNumber(item)) {
        double v = item->valuedouble;
        cfg.volume_percent = (v < 0.0) ? 0U : (v > 100.0 ? 100U : (uint8_t)v);
    }
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "waveform")) != NULL && cJSON_IsNumber(item)) {
        int w = item->valueint;
        if (w >= 0 && w < (int)THEREMIN_WAVE_COUNT) {
            cfg.waveform = (theremin_wave_t)w;
        }
    }
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "freq_min_hz")) != NULL && cJSON_IsNumber(item)) {
        double v = item->valuedouble;
        cfg.freq_min_hz = (v < 0.0) ? 0U : (v > 65535.0 ? 65535U : (uint16_t)v);
    }
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "freq_max_hz")) != NULL && cJSON_IsNumber(item)) {
        double v = item->valuedouble;
        cfg.freq_max_hz = (v < 0.0) ? 0U : (v > 65535.0 ? 65535U : (uint16_t)v);
    }
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "exp_mapping")) != NULL && cJSON_IsBool(item)) {
        cfg.exp_mapping = cJSON_IsTrue(item);
    }
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "adc_min")) != NULL && cJSON_IsNumber(item)) {
        double v = item->valuedouble;
        cfg.adc_min = (v < 0.0) ? 0U : (v > 4095.0 ? 4095U : (uint16_t)v);
    }
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "adc_max")) != NULL && cJSON_IsNumber(item)) {
        double v = item->valuedouble;
        cfg.adc_max = (v < 0.0) ? 0U : (v > 4095.0 ? 4095U : (uint16_t)v);
    }
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "invert_pitch")) != NULL && cJSON_IsBool(item)) {
        cfg.invert_pitch = cJSON_IsTrue(item);
    }
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "ema_alpha")) != NULL && cJSON_IsNumber(item)) {
        cfg.ema_alpha = (float)item->valuedouble;
    }
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "adc_oversample")) != NULL && cJSON_IsNumber(item)) {
        double v = item->valuedouble;
        cfg.adc_oversample = (v < 1.0) ? 1U : (v > 64.0 ? 64U : (uint8_t)v);
    }
    if ((item = cJSON_GetObjectItemCaseSensitive(root, "poll_period_ms")) != NULL && cJSON_IsNumber(item)) {
        double v = item->valuedouble;
        cfg.poll_period_ms = (v < 5.0) ? 5U : (v > 100.0 ? 100U : (uint8_t)v);
    }

    cJSON_Delete(root);

    app_config_set(&cfg);
    app_config_get(&cfg);
    apply_synth_config(&cfg);

    return send_config_json(req, &cfg);
}

static esp_err_t config_save_post_handler(httpd_req_t *req)
{
    esp_err_t err = app_config_save_nvs();
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    if (err == ESP_OK) {
        return httpd_resp_sendstr(req, "{\"ok\":true}");
    }

    httpd_resp_set_status(req, "500 Internal Server Error");
    return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"nvs_save_failed\"}");
}

static esp_err_t config_reset_post_handler(httpd_req_t *req)
{
    theremin_config_t cfg;
    app_config_reset_defaults(&cfg);
    apply_synth_config(&cfg);
    return send_config_json(req, &cfg);
}

static esp_err_t captive_portal_404_handler(httpd_req_t *req, httpd_err_code_t err)
{
    (void)err;
    if (strncmp(req->uri, "/api/", 5) == 0) {
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_set_type(req, "application/json; charset=utf-8");
        httpd_resp_sendstr(req, "{\"error\":\"not_found\"}");
        return ESP_OK;
    }

    /* Redirigir peticiones desconocidas (sondas de portal cautivo Android/iOS/Windows) */
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req,
                       "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
                       "<meta http-equiv=\"refresh\" content=\"0;url=http://192.168.4.1/\">"
                       "</head><body><a href=\"http://192.168.4.1/\">Abrir Theremin v2</a></body></html>");
    return ESP_OK;
}

esp_err_t web_server_start(theremin_synth_t *synth)
{
    s_synth = synth;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.core_id = 0;
    config.stack_size = 6144;
    config.max_uri_handlers = 8;
    config.lru_purge_enable = true;

    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error iniciando servidor HTTP: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t uris[] = {
        { .uri = "/",                 .method = HTTP_GET,  .handler = root_get_handler },
        { .uri = "/api/status",       .method = HTTP_GET,  .handler = status_get_handler },
        { .uri = "/api/config",       .method = HTTP_GET,  .handler = config_get_handler },
        { .uri = "/api/config",       .method = HTTP_POST, .handler = config_post_handler },
        { .uri = "/api/config/save",  .method = HTTP_POST, .handler = config_save_post_handler },
        { .uri = "/api/config/reset", .method = HTTP_POST, .handler = config_reset_post_handler },
    };

    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &uris[i]));
    }

    ESP_ERROR_CHECK(httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, captive_portal_404_handler));

    ESP_LOGI(TAG, "Servidor HTTP iniciado en http://192.168.4.1/ (Core 0)");
    return ESP_OK;
}
