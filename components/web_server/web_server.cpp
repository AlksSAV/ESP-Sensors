/*
 * Web Server Implementation for ESP32-C6
 * HTTP server with sensor data endpoints
 */

#include "web_server.h"
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_wifi.h>
#include <esp_event.h>
#include <esp_http_server.h>
#include <nvs_flash.h>
#include <esp_netif.h>
#include <lwip/err.h>
#include <string.h>
#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

static const char *TAG = "web_server";
/* Параметры точки доступа (AP); могут быть переопределены web_server_init() */
static char WIFI_SSID[33] = CONFIG_ESP_SENSORS_AP_SSID;
static char WIFI_PASS[65] = CONFIG_ESP_SENSORS_AP_PASSWORD;

static sensor_data_t g_sensor_data = {0};
static httpd_handle_t http_server_handle = NULL;
/* Мьютекс защищает g_sensor_data: запись из LVGL-задачи, чтение из httpd-задачи */
static SemaphoreHandle_t sensor_mutex = NULL;

static inline void sensor_lock(void) {
    if (sensor_mutex) xSemaphoreTake(sensor_mutex, portMAX_DELAY);
}

static inline void sensor_unlock(void) {
    if (sensor_mutex) xSemaphoreGive(sensor_mutex);
}

static esp_err_t validate_ap_credentials(void) {
    size_t ssid_len = strlen(WIFI_SSID);
    size_t password_len = strlen(WIFI_PASS);

    if (ssid_len == 0 || ssid_len > 32) {
        ESP_LOGE(TAG, "Invalid AP SSID length: %u", (unsigned)ssid_len);
        return ESP_ERR_INVALID_ARG;
    }
    if (password_len < 8 || password_len > 63) {
        ESP_LOGE(TAG, "Invalid AP password length: %u", (unsigned)password_len);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static const char HTML_PAGE[] =
"<!DOCTYPE html>"
"<html lang=\"ru\">"
"<head>"
"  <meta charset=\"UTF-8\">"
"  <meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">"
"  <title>ESP32-C6 Monitor</title>"
"  <style>"
"    * { margin: 0; padding: 0; box-sizing: border-box; }"
"    body { font-family: 'Segoe UI', Tahoma, Geneva, Verdana, sans-serif;"
"      background: #0a0a1a; color: #ffffff; display: flex;"
"      flex-direction: column; align-items: center; min-height: 100vh; padding: 20px; }"
"    h1 { font-size: 1.5rem; margin: 10px 0 5px; }"
"    .sensor-card { background: #1a1a2e; border-radius: 8px; padding: 20px;"
"      margin: 8px 0; width: 100%; max-width: 400px; border-left: 4px solid; }"
"    .sensor-card.temp   { border-left-color: #ff7777; }"
"    .sensor-card.hum    { border-left-color: #77aaff; }"
"    .sensor-card.ah     { border-left-color: #77ddaa; }"
"    .sensor-card.pres   { border-left-color: #ffbb66; }"
"    .sensor-card.mix    { border-left-color: #cc88ff; }"
"    .sensor-card.dew    { border-left-color: #66d9ff; }"
"    .sensor-label { font-size: 0.85rem; opacity: 0.7; margin-bottom: 5px; }"
"    .sensor-value { font-size: 2rem; font-weight: bold; }"
"    .sensor-unit  { font-size: 1rem; opacity: 0.6; }"
"    .status { margin-top: 20px; font-size: 0.8rem; opacity: 0.4; }"
"    #loading { opacity: 0.3; text-align: center; margin-top: 40px; }"
"  </style>"
"</head>"
"<body>"
"  <h1>ESP32-C6 Monitor</h1>"
"  <div id=\"loading\">Loading...</div>"
"  <div class=\"sensor-card temp\">"
"    <div class=\"sensor-label\">Temperature</div>"
"    <div class=\"sensor-value\" id=\"temp\">--.-</div>"
"    <span class=\"sensor-unit\">°C</span></div>"
"  <div class=\"sensor-card hum\">"
"    <div class=\"sensor-label\">Relative Humidity</div>"
"    <div class=\"sensor-value\" id=\"rh\">--.-</div>"
"    <span class=\"sensor-unit\">%RH</span></div>"
"  <div class=\"sensor-card ah\">"
"    <div class=\"sensor-label\">Absolute Humidity</div>"
"    <div class=\"sensor-value\" id=\"ah\">--.-</div>"
"    <span class=\"sensor-unit\">g/m³</span></div>"
"  <div class=\"sensor-card pres\">"
"    <div class=\"sensor-label\">Pressure</div>"
"    <div class=\"sensor-value\" id=\"pres\">---.-</div>"
"    <span class=\"sensor-unit\">hPa</span></div>"
"  <div class=\"sensor-card mix\">"
"    <div class=\"sensor-label\">Humidity Ratio</div>"
"    <div class=\"sensor-value\" id=\"mix\">--.-</div>"
"    <span class=\"sensor-unit\">g/kg</span></div>"
"  <div class=\"sensor-card dew\">"
"    <div class=\"sensor-label\">Dew Point</div>"
"    <div class=\"sensor-value\" id=\"dew\">--.-</div>"
"    <span class=\"sensor-unit\">°C</span></div>"
"  <div class=\"status\">ESP32-C6 <span id=\"ip\">...</span></div>"
"  <script>"
"    function updateSensors() {"
"      fetch('/api/sensors').then(r => r.json()).then(data => {"
"        document.getElementById('temp').textContent = data.temp.toFixed(1);"
"        document.getElementById('rh').textContent = data.rh.toFixed(1);"
"        document.getElementById('ah').textContent = data.ah.toFixed(2);"
"        document.getElementById('pres').textContent = data.pres.toFixed(1);"
"        document.getElementById('mix').textContent = data.x.toFixed(1);"
"        document.getElementById('dew').textContent = data.dew.toFixed(1);"
"      }).catch(() => { document.getElementById('temp').textContent = 'Err'; });"
"    }"
"    document.getElementById('ip').textContent = window.location.hostname;"
"    updateSensors(); setInterval(updateSensors, 2000);"
"  </script>"
"</body>"
"</html>";

static esp_err_t root_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_sendstr(req, HTML_PAGE);
    return ESP_OK;
}

static esp_err_t sensors_handler(httpd_req_t *req) {
    /* Копируем снимок под мьютексом, форматирование — вне секции */
    sensor_data_t snapshot;
    web_server_get_sensors(&snapshot);
    char json[192];
    snprintf(json, sizeof(json),
        "{\"temp\":%.1f,\"rh\":%.1f,\"ah\":%.2f,\"pres\":%.1f,\"x\":%.2f,\"dew\":%.1f}",
        snapshot.temperature, snapshot.relative_humidity,
        snapshot.absolute_humidity, snapshot.pressure,
        snapshot.mixing_ratio, snapshot.dew_point);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json);
    return ESP_OK;
}

static const httpd_uri_t uris[] = {
    { .uri = "/", .method = HTTP_GET, .handler = root_handler, .user_ctx = NULL },
    { .uri = "/api/sensors", .method = HTTP_GET, .handler = sensors_handler, .user_ctx = NULL }
};

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *c = (wifi_event_ap_staconnected_t *)event_data;
        ESP_LOGI(TAG, "Station " MACSTR " joined, AID=%d", MAC2STR(c->mac), c->aid);
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *d = (wifi_event_ap_stadisconnected_t *)event_data;
        ESP_LOGI(TAG, "Station " MACSTR " left, AID=%d", MAC2STR(d->mac), d->aid);
    }
}

static esp_err_t wifi_init_ap(void) {
    esp_err_t credential_result = validate_ap_credentials();
    if (credential_result != ESP_OK) {
        return credential_result;
    }

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));

    wifi_config_t wc = {};
    snprintf((char *)wc.ap.ssid, sizeof(wc.ap.ssid), "%s", WIFI_SSID);
    wc.ap.ssid_len = strlen(WIFI_SSID);
    snprintf((char *)wc.ap.password, sizeof(wc.ap.password), "%s", WIFI_PASS);
    wc.ap.channel = 1;
    wc.ap.max_connection = 4;
    wc.ap.authmode = WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "AP \"%s\" started. Connect and open http://192.168.4.1", WIFI_SSID);
    return ESP_OK;
}

static esp_err_t http_server_start(sensor_data_t *sdata) {
    sensor_mutex = xSemaphoreCreateMutex();
    if (sensor_mutex == NULL) {
        ESP_LOGE(TAG, "Failed to create sensor mutex");
        return ESP_FAIL;
    }
    /* Начальное значение */
    sensor_lock();
    g_sensor_data.temperature = sdata->temperature;
    g_sensor_data.relative_humidity = sdata->relative_humidity;
    g_sensor_data.absolute_humidity = sdata->absolute_humidity;
    g_sensor_data.pressure = sdata->pressure;
    g_sensor_data.mixing_ratio = sdata->mixing_ratio;
    g_sensor_data.dew_point = sdata->dew_point;
    sensor_unlock();

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.task_priority = 5;
    config.stack_size = 4096;
    config.max_uri_handlers = 4;
    ESP_ERROR_CHECK(httpd_start(&http_server_handle, &config));
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(http_server_handle, &uris[i]));
    }
    ESP_LOGI(TAG, "HTTP server started on port %d", config.server_port);
    return ESP_OK;
}

esp_err_t web_server_init(const char *ssid, const char *password, sensor_data_t *sensor_data) {
    ESP_LOGI(TAG, "Initializing web server");
    if (ssid != NULL && strlen(ssid) > 0) {
        snprintf(WIFI_SSID, sizeof(WIFI_SSID), "%s", ssid);
    }
    if (password != NULL && strlen(password) > 0) {
        snprintf(WIFI_PASS, sizeof(WIFI_PASS), "%s", password);
    }
    if (wifi_init_ap() != ESP_OK) {
        ESP_LOGE(TAG, "AP init failed");
        return ESP_FAIL;
    }
    if (http_server_start(sensor_data) != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server start failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

void web_server_get_sensors(sensor_data_t *out) {
    if (out == NULL) return;
    sensor_lock();
    *out = g_sensor_data;
    sensor_unlock();
}

void web_server_set_sensors(const sensor_data_t *sd) {
    if (sd == NULL) return;
    sensor_lock();
    g_sensor_data = *sd;
    sensor_unlock();
}