/*
 * Waveshare ESP32-C6-LCD-1.47 Sensor Display Demo
 * 
 * Отображает на дисплее:
 *   - Температура (демо-значение, 26°C)
 *   - Относительная влажность (демо-значение, 45%)
 *   - Абсолютная влажность (расчётная по формуле)
 *   - Давление (демо-значение, 1013.25 hPa)
 *   - Влагосодержание, точка росы, ощущаемая температура (расчётные)
 *
 * Веб-сервер на порту 80:
 *   / — HTML страница с данными
 *   /api/sensors — JSON API
 *
 * Когда подключишь SHT45 и BMP581 — заменишь демо-данные на реальные.
 */

#include <esp_log.h>
#include <math.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "display_driver.h"
#include "lvgl_port.h"
#include "web_server.h"

/* Декларация используемых шрифтов (LVGL v8 требует LV_FONT_DECLARE) */
LV_FONT_DECLARE(lv_font_montserrat_16);

static const char *TAG = "main";

#define UPDATE_INTERVAL_MS 2000

/* Демо-базовые значения */
static const float BASE_TEMP = 26.0f;
static const float BASE_RH   = 45.0f;
static const float BASE_PRES = 1013.25f;

/* Общие данные сенсоров (для дисплея и веб-сервера) */
static sensor_data_t sensor_data = {
    .temperature = BASE_TEMP,
    .relative_humidity = BASE_RH,
    .absolute_humidity = 0.0f,
    .pressure = BASE_PRES,
    .dew_point = 0.0f,
    .mixing_ratio = 0.0f,
    .feels_like = 0.0f
};

/* Указатели на метки (для обновления из таймера) */
static lv_obj_t *t_label  = NULL;
static lv_obj_t *h_label  = NULL;
static lv_obj_t *ah_label = NULL;
static lv_obj_t *p_label  = NULL;
static lv_obj_t *x_label  = NULL;
static lv_obj_t *dew_label = NULL;
static lv_obj_t *feel_label = NULL;

/*
 * Расчёт абсолютной влажности (г/м³):
 *   AH = (2.1674 * e) / (273.15 + T)
 *   e = RH/100 * 6.112 * exp(17.62*T / (243.12 + T))
 * e — давление насыщенного пара (гПа/hPa)
 */
static float calc_saturation_vapor_pressure(float temp_c)
{
    return 6.112f * expf(17.62f * temp_c / (243.12f + temp_c));
}

/*
 * Влагосодержание (g/kg) — масса водяного пара на кг сухого воздуха:
 *   X = 622 * e / (P - e)
 *   e — давление пара (hPa), P — атмосферное давление (hPa)
 */
static float calc_mixing_ratio(float temp_c, float rel_humidity, float pressure)
{
    float e_sat = calc_saturation_vapor_pressure(temp_c);
    float e = (rel_humidity / 100.0f) * e_sat;  /* фактическое давление пара */
    if (pressure <= e) return 0.0f;
    return 622.0f * e / (pressure - e);
}

/*
 * Точка росы (°C) — обратная формула Magnus:
 *   Td = 243.12 * gamma / (17.62 - gamma)
 *   gamma = ln(RH/100) + 17.62*T / (243.12 + T)
 */
static float calc_dew_point(float temp_c, float rel_humidity)
{
    float e_sat = calc_saturation_vapor_pressure(temp_c);
    float e = (rel_humidity / 100.0f) * e_sat;
    if (e <= 0.0f) return temp_c;
    float gamma = logf(e / 6.112f);
    return 243.12f * gamma / (17.62f - gamma);
}

/*
 * Ощущаемая температура (Heat Index, °C):
 * Простая модель: при RH<30% и T<35°C ~ T,
 * при высоких значениях — учитываем влажность.
 */
static float calc_feels_like(float temp_c, float rel_humidity)
{
    if (temp_c < 27.0f) return temp_c;
    /* Rothfusz regression (упрощённая, °C → °F → °C) */
    float tf = temp_c * 9.0f / 5.0f + 32.0f;
    float rh = rel_humidity;
    float hi = (-42.379f + 2.04901524f * tf + 10.14333127f * rh
        - 0.22475541f * tf * rh - 0.00683783f * tf * tf
        - 0.05481717f * rh * rh + 0.00122874f * tf * tf * rh
        + 0.00085282f * tf * rh * rh - 0.00000199f * tf * tf * rh * rh);
    /* Коррекции */
    if (rh < 13.0f && tf >= 80.0f && tf <= 112.0f) {
        float adj = (rh - 13.0f) / 4.0f;
        hi -= adj * (95.0f - tf) * 0.25f;
    }
    if (rh > 85.0f && tf >= 80.0f && tf <= 87.0f) {
        float adj = (rh - 85.0f) / 10.0f;
        hi += adj * (87.0f - tf) * 0.1f;
    }
    return (hi - 32.0f) * 5.0f / 9.0f;
}

/*
 * Имитация показаний датчиков (пока SHT45/BMP581 не подключены):
 * медленный синусоидальный дрейф вокруг базовых значений + небольшой шум.
 * Периоды: T ~3.5 мин, RH ~5 мин, P ~12 мин — правдоподобная «погода».
 */
static void simulate_sensors(sensor_data_t *sd)
{
    static uint32_t tick = 0;
    tick++;
    float t = (float)tick * (UPDATE_INTERVAL_MS / 1000.0f);  /* секунды с запуска */

    /* Псевдослучайный шум: детерминированный, дешёвый (LCG-остаток) */
    float noise = (float)((tick * 1103515245u + 12345u) % 1000) / 1000.0f - 0.5f;

    sd->temperature = BASE_TEMP + 2.0f * sinf(t / 105.0f) + 0.1f * noise;
    sd->relative_humidity = BASE_RH + 8.0f * sinf(t / 150.0f + 1.0f) + 0.2f * noise;
    if (sd->relative_humidity < 5.0f) sd->relative_humidity = 5.0f;
    if (sd->relative_humidity > 98.0f) sd->relative_humidity = 98.0f;
    sd->pressure = BASE_PRES + 3.0f * sinf(t / 360.0f + 2.0f) + 0.05f * noise;
}

static void sensor_timer_cb(lv_timer_t *t)
{
    (void)t;
    char buf[48];

    /* Имитация входных показаний (заменится на реальные SHT45/BMP581) */
    simulate_sensors(&sensor_data);

    /* Считаем давление насыщенного пара и фактическое */
    float e_sat = calc_saturation_vapor_pressure(sensor_data.temperature);
    float e = (sensor_data.relative_humidity / 100.0f) * e_sat;

    /* Обновляем данные (эта задача — единственный производитель) */
    sensor_data.absolute_humidity = (2.1674f * e) / (273.15f + sensor_data.temperature);
    sensor_data.mixing_ratio = calc_mixing_ratio(
        sensor_data.temperature,
        sensor_data.relative_humidity,
        sensor_data.pressure
    );
    sensor_data.dew_point = calc_dew_point(
        sensor_data.temperature,
        sensor_data.relative_humidity
    );
    sensor_data.feels_like = calc_feels_like(
        sensor_data.temperature,
        sensor_data.relative_humidity
    );

    /* Публикуем снимок для веб-сервера (защищённый доступ внутри компонента) */
    web_server_set_sensors(&sensor_data);

    /* Дисплей */
    snprintf(buf, sizeof(buf), "T: %+.1f C", sensor_data.temperature);
    lv_label_set_text(t_label, buf);

    snprintf(buf, sizeof(buf), "RH: %.1f %%", sensor_data.relative_humidity);
    lv_label_set_text(h_label, buf);

    snprintf(buf, sizeof(buf), "AH: %.2f g/m3", sensor_data.absolute_humidity);
    lv_label_set_text(ah_label, buf);

    snprintf(buf, sizeof(buf), "P: %.1f hPa", sensor_data.pressure);
    lv_label_set_text(p_label, buf);

    snprintf(buf, sizeof(buf), "X: %.1f g/kg", sensor_data.mixing_ratio);
    lv_label_set_text(x_label, buf);

    snprintf(buf, sizeof(buf), "Td: %+.1f C", sensor_data.dew_point);
    lv_label_set_text(dew_label, buf);

    snprintf(buf, sizeof(buf), "Feel: %+.1f C", sensor_data.feels_like);
    lv_label_set_text(feel_label, buf);
}

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "=== ESP32-C6 Sensor Display Demo ===");

    /* 1. Дисплей + LVGL (без запуска задачи!) */
    if (lvgl_port_init() != ESP_OK) {
        ESP_LOGE(TAG, "LVGL init failed");
        return;
    }

    /* 2. Создаём UI ПОСЛЕ инициализации, ДО запуска lv_timer_handler */
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0A0A1A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    /* Заголовок */
    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "ESP32-C6 Monitor");
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* Разделитель */
    lv_obj_t *sep = lv_line_create(scr);
    static lv_point_t pts[] = { {5, 34}, {LCD_WIDTH - 5, 34} };
    lv_line_set_points(sep, pts, 2);
    lv_obj_set_style_line_color(sep, lv_color_hex(0x333355), LV_PART_MAIN);
    lv_obj_set_style_line_width(sep, 1, LV_PART_MAIN);
    lv_obj_align(sep, LV_ALIGN_TOP_MID, 0, 36);

    /* Строка 1 — Температура */
    t_label = lv_label_create(scr);
    lv_label_set_text(t_label, "T: --.- C");
    lv_obj_set_style_text_color(t_label, lv_color_hex(0xFF7777), LV_PART_MAIN);
    lv_obj_set_style_text_font(t_label, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_align(t_label, LV_ALIGN_TOP_LEFT, 12, 52);

    /* Строка 2 — Относительная влажность */
    h_label = lv_label_create(scr);
    lv_label_set_text(h_label, "RH: --.- %");
    lv_obj_set_style_text_color(h_label, lv_color_hex(0x77AAFF), LV_PART_MAIN);
    lv_obj_set_style_text_font(h_label, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_align(h_label, LV_ALIGN_TOP_LEFT, 12, 80);

    /* Строка 3 — Абсолютная влажность */
    ah_label = lv_label_create(scr);
    lv_label_set_text(ah_label, "AH: --.- g/m3");
    lv_obj_set_style_text_color(ah_label, lv_color_hex(0x77DDAA), LV_PART_MAIN);
    lv_obj_set_style_text_font(ah_label, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_align(ah_label, LV_ALIGN_TOP_LEFT, 12, 108);

    /* Строка 4 — Давление */
    p_label = lv_label_create(scr);
    lv_label_set_text(p_label, "P: ---.- hPa");
    lv_obj_set_style_text_color(p_label, lv_color_hex(0xFFBB66), LV_PART_MAIN);
    lv_obj_set_style_text_font(p_label, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_align(p_label, LV_ALIGN_TOP_LEFT, 12, 136);

    /* Строка 5 — Влагосодержание */
    x_label = lv_label_create(scr);
    lv_label_set_text(x_label, "X: --.- g/kg");
    lv_obj_set_style_text_color(x_label, lv_color_hex(0xCC88FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(x_label, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_align(x_label, LV_ALIGN_TOP_LEFT, 12, 164);

    /* Строка 6 — Точка росы */
    dew_label = lv_label_create(scr);
    lv_label_set_text(dew_label, "Td: --.- C");
    lv_obj_set_style_text_color(dew_label, lv_color_hex(0x66D9FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(dew_label, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_align(dew_label, LV_ALIGN_TOP_LEFT, 12, 192);

    /* Строка 7 — Ощущаемая температура */
    feel_label = lv_label_create(scr);
    lv_label_set_text(feel_label, "Feel: --.- C");
    lv_obj_set_style_text_color(feel_label, lv_color_hex(0xFF9955), LV_PART_MAIN);
    lv_obj_set_style_text_font(feel_label, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_align(feel_label, LV_ALIGN_TOP_LEFT, 12, 220);

    /* Подпись внизу */
    lv_obj_t *footer = lv_label_create(scr);
    lv_label_set_text(footer, "AP: ESP-Sensors\nhttp://192.168.4.1");
    lv_obj_set_style_text_color(footer, lv_color_hex(0x444466), LV_PART_MAIN);
    lv_obj_set_style_text_align(footer, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(footer, LV_ALIGN_BOTTOM_MID, 0, -10);

    /* 3. Таймер LVGL для обновления данных (без гонки — в контексте LVGL) */
    lv_timer_create(sensor_timer_cb, UPDATE_INTERVAL_MS, NULL);

    ESP_LOGI(TAG, "UI ready. Starting LVGL loop");

    /* 4. Инициализация веб-сервера (SoftAP + HTTP) */
    ESP_LOGI(TAG, "Starting web server AP...");
    web_server_init(NULL, NULL, &sensor_data);
    ESP_LOGI(TAG, "Web server AP ready. Connect to \"ESP-Sensors\", open http://192.168.4.1");

    /* 5. Главный цикл — lv_timer_handler в той же задаче */
    while (1) {
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}
