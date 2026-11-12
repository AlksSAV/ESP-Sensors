/*
 * Waveshare ESP32-C6-LCD-1.47 Sensor Display Demo
 * 
 * Горизонтальный дисплей 320x172:
 *   - Верхняя панель: 7 параметров (компактно)
 *   - Нижняя область: 7 слайдов с автоперелистыванием (5 сек)
 *
 * Веб-сервер на порте 80:
 *   / — HTML страница с данными
 *   /api/sensors — JSON API
 */

#include <esp_log.h>
#include <math.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "display_driver.h"
#include "lvgl_port.h"
#include "web_server.h"

/* Декларация используемых шрифтов */
LV_FONT_DECLARE(lv_font_montserrat_16);
LV_FONT_DECLARE(lv_font_montserrat_48);

static const char *TAG = "main";

#define UPDATE_INTERVAL_MS 2000
#define SLIDE_INTERVAL_MS  5000

/* Демо-базовые значения */
static const float BASE_TEMP = 26.0f;
static const float BASE_RH   = 45.0f;
static const float BASE_PRES = 1013.25f;

/* Общие данные сенсоров */
static sensor_data_t sensor_data = {
    .temperature = BASE_TEMP,
    .relative_humidity = BASE_RH,
    .absolute_humidity = 0.0f,
    .pressure = BASE_PRES,
    .dew_point = 0.0f,
    .mixing_ratio = 0.0f,
    .feels_like = 0.0f
};

/* Метки обзорного экрана */
static lv_obj_t *overview_labels[7] = {NULL};

/* Слайды */
static lv_obj_t *slides[7] = {NULL};
static lv_obj_t *slide_titles[7] = {NULL};
static lv_obj_t *slide_values[7] = {NULL};
static int current_slide = 0;

/* Имена параметров */
static const char *param_names[] = {
    "Temperature", "Humidity", "Abs. Humidity", "Pressure",
    "Mixing Ratio", "Dew Point", "Feels Like"
};

/* Цвета параметров */
static const lv_color_t param_colors[] = {
    lv_color_hex(0xFF7777),  /* красный     — T    */
    lv_color_hex(0x77AAFF),  /* синий       — RH   */
    lv_color_hex(0x77DDAA),  /* зелёный     — AH   */
    lv_color_hex(0xFFBB66),  /* оранжевый  — P    */
    lv_color_hex(0xCC88FF),  /* фиолетовый  — X    */
    lv_color_hex(0x66D9FF),  /* голубой     — Td   */
    lv_color_hex(0xFF9955),  /* жёлто-оран — Feel */
};

/*
 * Переключение слайда
 */
static void switch_to_slide(int idx)
{
    if (idx < 0 || idx >= 7) return;
    if (idx == current_slide) return;
    
    /* Скрыть текущий */
    lv_obj_add_flag(slides[current_slide], LV_OBJ_FLAG_HIDDEN);
    
    /* Показать новый */
    current_slide = idx;
    lv_obj_clear_flag(slides[current_slide], LV_OBJ_FLAG_HIDDEN);
}

/*
 * Автоперелистывание слайдов
 */
static void slide_auto_timer_cb(lv_timer_t *tm)
{
    (void)tm;
    switch_to_slide((current_slide + 1) % 7);
}

/*
 * Расчёт: давление насыщенного пара (гПа)
 */
static float calc_saturation_vapor_pressure(float temp_c)
{
    return 6.112f * expf(17.62f * temp_c / (243.12f + temp_c));
}

/*
 * Влагосодержание (g/kg)
 */
static float calc_mixing_ratio(float temp_c, float rel_humidity, float pressure)
{
    float e_sat = calc_saturation_vapor_pressure(temp_c);
    float e = (rel_humidity / 100.0f) * e_sat;
    if (pressure <= e) return 0.0f;
    return 622.0f * e / (pressure - e);
}

/*
 * Точка росы (°C)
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
 * Ощущаемая температура (Heat Index, °C)
 */
static float calc_feels_like(float temp_c, float rel_humidity)
{
    if (temp_c < 27.0f) return temp_c;
    float tf = temp_c * 9.0f / 5.0f + 32.0f;
    float rh = rel_humidity;
    float hi = (-42.379f + 2.04901524f * tf + 10.14333127f * rh
        - 0.22475541f * tf * rh - 0.00683783f * tf * tf
        - 0.05481717f * rh * rh + 0.00122874f * tf * tf * rh
        + 0.00085282f * tf * rh * rh - 0.00000199f * tf * tf * rh * rh);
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
 * Имитация показаний датчиков
 */
static void simulate_sensors(sensor_data_t *sd)
{
    static uint32_t tick = 0;
    tick++;
    float t = (float)tick * (UPDATE_INTERVAL_MS / 1000.0f);
    float noise = (float)((tick * 1103515245u + 12345u) % 1000) / 1000.0f - 0.5f;

    sd->temperature = BASE_TEMP + 2.0f * sinf(t / 105.0f) + 0.1f * noise;
    sd->relative_humidity = BASE_RH + 8.0f * sinf(t / 150.0f + 1.0f) + 0.2f * noise;
    if (sd->relative_humidity < 5.0f) sd->relative_humidity = 5.0f;
    if (sd->relative_humidity > 98.0f) sd->relative_humidity = 98.0f;
    sd->pressure = BASE_PRES + 3.0f * sinf(t / 360.0f + 2.0f) + 0.05f * noise;
}

/*
 * Обновление всех значений (обзор + слайды)
 */
static void update_sensor_display(void)
{
    char buf[48];

    /* Имитация */
    simulate_sensors(&sensor_data);

    /* Расчёт производных */
    float e_sat = calc_saturation_vapor_pressure(sensor_data.temperature);
    float e = (sensor_data.relative_humidity / 100.0f) * e_sat;
    sensor_data.absolute_humidity = (2.1674f * e) / (273.15f + sensor_data.temperature);
    sensor_data.mixing_ratio = calc_mixing_ratio(
        sensor_data.temperature, sensor_data.relative_humidity, sensor_data.pressure);
    sensor_data.dew_point = calc_dew_point(sensor_data.temperature, sensor_data.relative_humidity);
    sensor_data.feels_like = calc_feels_like(sensor_data.temperature, sensor_data.relative_humidity);

    /* Публикация для веб-сервера */
    web_server_set_sensors(&sensor_data);

    /* ---- Обзорная панель (верхние компактные метки) ---- */
    snprintf(buf, sizeof(buf), "%.1f°C", sensor_data.temperature);
    lv_label_set_text(overview_labels[0], buf);

    snprintf(buf, sizeof(buf), "%.1f%%", sensor_data.relative_humidity);
    lv_label_set_text(overview_labels[1], buf);

    snprintf(buf, sizeof(buf), "%.2f", sensor_data.absolute_humidity);
    lv_label_set_text(overview_labels[2], buf);

    snprintf(buf, sizeof(buf), "%.1f hPa", sensor_data.pressure);
    lv_label_set_text(overview_labels[3], buf);

    snprintf(buf, sizeof(buf), "%.1f", sensor_data.mixing_ratio);
    lv_label_set_text(overview_labels[4], buf);

    snprintf(buf, sizeof(buf), "%.1f°C", sensor_data.dew_point);
    lv_label_set_text(overview_labels[5], buf);

    snprintf(buf, sizeof(buf), "%.1f°C", sensor_data.feels_like);
    lv_label_set_text(overview_labels[6], buf);

    /* ---- Слайды (большие значения, однострочно) ---- */
    snprintf(buf, sizeof(buf), "%.1f°C", sensor_data.temperature);
    lv_label_set_text(slide_values[0], buf);

    snprintf(buf, sizeof(buf), "%.1f%%", sensor_data.relative_humidity);
    lv_label_set_text(slide_values[1], buf);

    snprintf(buf, sizeof(buf), "%.2f g/m3", sensor_data.absolute_humidity);
    lv_label_set_text(slide_values[2], buf);

    snprintf(buf, sizeof(buf), "%.1f hPa", sensor_data.pressure);
    lv_label_set_text(slide_values[3], buf);

    snprintf(buf, sizeof(buf), "%.1f g/kg", sensor_data.mixing_ratio);
    lv_label_set_text(slide_values[4], buf);

    snprintf(buf, sizeof(buf), "%.1f°C", sensor_data.dew_point);
    lv_label_set_text(slide_values[5], buf);

    snprintf(buf, sizeof(buf), "%.1f°C", sensor_data.feels_like);
    lv_label_set_text(slide_values[6], buf);
}

/*
 * Создание обзорной панели (верхняя полоса)
 */
static lv_obj_t *create_overview_panel(void)
{
    lv_obj_t *panel = lv_obj_create(lv_scr_act());
    lv_obj_set_size(panel, LCD_WIDTH, 50);
    lv_obj_set_pos(panel, 0, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x111122), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(panel, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_row(panel, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_column(panel, 2, LV_PART_MAIN);

    /* Горизонтальная раскладка с wrap */
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(panel, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* 7 компактных меток */
    const char *labels[] = {"--.-°C", "--.-%", "--.2f", "---. hPa", "--.1f", "--.-°C", "--.-°C"};
    (void)labels; /* форматы разные, задаём явно ниже */

    overview_labels[0] = lv_label_create(panel);
    lv_label_set_text(overview_labels[0], "--.-°C");
    lv_obj_set_style_text_color(overview_labels[0], param_colors[0], LV_PART_MAIN);
    lv_obj_set_style_text_font(overview_labels[0], &lv_font_montserrat_16, LV_PART_MAIN);

    overview_labels[1] = lv_label_create(panel);
    lv_label_set_text(overview_labels[1], "--.-%");
    lv_obj_set_style_text_color(overview_labels[1], param_colors[1], LV_PART_MAIN);
    lv_obj_set_style_text_font(overview_labels[1], &lv_font_montserrat_16, LV_PART_MAIN);

    overview_labels[2] = lv_label_create(panel);
    lv_label_set_text(overview_labels[2], "--.2f");
    lv_obj_set_style_text_color(overview_labels[2], param_colors[2], LV_PART_MAIN);
    lv_obj_set_style_text_font(overview_labels[2], &lv_font_montserrat_16, LV_PART_MAIN);

    overview_labels[3] = lv_label_create(panel);
    lv_label_set_text(overview_labels[3], "---. hPa");
    lv_obj_set_style_text_color(overview_labels[3], param_colors[3], LV_PART_MAIN);
    lv_obj_set_style_text_font(overview_labels[3], &lv_font_montserrat_16, LV_PART_MAIN);

    overview_labels[4] = lv_label_create(panel);
    lv_label_set_text(overview_labels[4], "--.1f");
    lv_obj_set_style_text_color(overview_labels[4], param_colors[4], LV_PART_MAIN);
    lv_obj_set_style_text_font(overview_labels[4], &lv_font_montserrat_16, LV_PART_MAIN);

    overview_labels[5] = lv_label_create(panel);
    lv_label_set_text(overview_labels[5], "--.-°C");
    lv_obj_set_style_text_color(overview_labels[5], param_colors[5], LV_PART_MAIN);
    lv_obj_set_style_text_font(overview_labels[5], &lv_font_montserrat_16, LV_PART_MAIN);

    overview_labels[6] = lv_label_create(panel);
    lv_label_set_text(overview_labels[6], "--.-°C");
    lv_obj_set_style_text_color(overview_labels[6], param_colors[6], LV_PART_MAIN);
    lv_obj_set_style_text_font(overview_labels[6], &lv_font_montserrat_16, LV_PART_MAIN);

    return panel;
}

/*
 * Создание слайдов (нижняя область экрана)
 * Один параметр = одна строка: большое значение + размерность
 */
static void create_slides(void)
{
    for (int i = 0; i < 7; i++) {
        /* Контейнер слайда — ниже обзорной панели (y = 50) */
        slides[i] = lv_obj_create(lv_scr_act());
        lv_obj_set_size(slides[i], LCD_WIDTH, LCD_HEIGHT - 50);
        lv_obj_set_pos(slides[i], 0, 50);
        lv_obj_set_style_bg_color(slides[i], lv_color_hex(0x0A0A1A), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(slides[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(slides[i], 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(slides[i], 0, LV_PART_MAIN);

        /* Вертикальная flex-раскладка: центр по вертикали */
        lv_obj_set_flex_flow(slides[i], LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(slides[i], LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        /* Большое значение + единицы в одну строку */
        slide_values[i] = lv_label_create(slides[i]);
        lv_label_set_text(slide_values[i], "---.---");
        lv_obj_set_style_text_color(slide_values[i], param_colors[i], LV_PART_MAIN);
        lv_obj_set_style_text_font(slide_values[i], &lv_font_montserrat_36, LV_PART_MAIN);
        lv_obj_set_style_text_align(slide_values[i], LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

        /* Подпись — маленькая, внизу */
        slide_titles[i] = lv_label_create(slides[i]);
        lv_label_set_text(slide_titles[i], param_names[i]);
        lv_obj_set_style_text_color(slide_titles[i], lv_color_hex(0x555577), LV_PART_MAIN);
        lv_obj_set_style_text_font(slide_titles[i], &lv_font_montserrat_16, LV_PART_MAIN);
        lv_obj_set_style_text_align(slide_titles[i], LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

        /* Скрыть все, кроме первого */
        if (i != 0) {
            lv_obj_add_flag(slides[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/*
 * Таймер обновления данных
 */
static void data_update_timer_cb(lv_timer_t *tm)
{
    (void)tm;
    update_sensor_display();
}

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "=== ESP32-C6 Sensor Display Demo ===");

    /* 1. Дисплей + LVGL */
    if (lvgl_port_init() != ESP_OK) {
        ESP_LOGE(TAG, "LVGL init failed");
        return;
    }

    /* 2. Фон экрана */
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0A0A1A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    /* 3. Обзорная панель (верх, 50px) */
    create_overview_panel();

    /* 4. Слайды (нижняя область, 122px) */
    create_slides();

    /* 5. Таймер обновления данных */
    lv_timer_create(data_update_timer_cb, UPDATE_INTERVAL_MS, NULL);

    /* 6. Таймер автоперелистывания */
    lv_timer_create(slide_auto_timer_cb, SLIDE_INTERVAL_MS, NULL);

    ESP_LOGI(TAG, "UI ready (%dx%d). Starting LVGL loop", LCD_WIDTH, LCD_HEIGHT);

    /* 7. Веб-сервер (SoftAP) */
    web_server_init(NULL, NULL, &sensor_data);
    ESP_LOGI(TAG, "Web server AP ready. Connect to \"ESP-Sensors\", open http://192.168.4.1");

    /* 8. Главный цикл */
    while (1) {
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}
