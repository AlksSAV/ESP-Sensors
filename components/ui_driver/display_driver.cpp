/*
 * Display Driver Implementation for Waveshare ESP32-C6-LCD-1.47
 * ST7789 LCD controller via SPI
 * LVGL v8 API
 */

#include "display_driver.h"
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <string.h>

static const char *TAG = "display_driver";
static spi_device_handle_t spi_handle;

/* ---------- Низкоуровневые функции SPI ---------- */

static void lcd_dc_control(bool data)
{
    gpio_set_level((gpio_num_t)LCD_PIN_DC, data ? 1 : 0);
}

static esp_err_t lcd_spi_write_command(uint8_t cmd)
{
    lcd_dc_control(false);  /* DC = 0 — команда */
    spi_transaction_t t = {
        .length = 8,
        .tx_buffer = &cmd,
    };
    return spi_device_polling_transmit(spi_handle, &t);
}

static esp_err_t lcd_spi_write_data(const uint8_t *data, size_t len)
{
    if (len == 0) return ESP_OK;
    lcd_dc_control(true);   /* DC = 1 — данные */
    spi_transaction_t t = {
        .length = len * 8,
        .tx_buffer = data,
    };
    return spi_device_polling_transmit(spi_handle, &t);
}

/* ---------- Инициализация ST7789 ---------- */

static esp_err_t lcd_init_commands(void)
{
    esp_err_t err;

    /* Sleep Out */
    err = lcd_spi_write_command(0x11);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(120));

    /* Memory Access Control — RGB, поворот 90° (портрет → ландшафт) */
    err = lcd_spi_write_command(0x36);
    if (err != ESP_OK) return err;
    uint8_t mac = 0x60;  /* MX=0, MY=1, MV=1, ML=0, RGB=1 → 90° */
    err = lcd_spi_write_data(&mac, 1);
    if (err != ESP_OK) return err;

    /* Pixel Format Set — 16 bit (RGB565) */
    err = lcd_spi_write_command(0x3A);
    if (err != ESP_OK) return err;
    uint8_t pixfmt = 0x05;
    err = lcd_spi_write_data(&pixfmt, 1);
    if (err != ESP_OK) return err;

    /* --- Полная инициализация ST7789 (по Waveshare) --- */
    uint8_t d;
    err = lcd_spi_write_command(0xB0); if (err != ESP_OK) return err;
    d = 0x00; err = lcd_spi_write_data(&d, 1); if (err != ESP_OK) return err;
    d = 0xE8; err = lcd_spi_write_data(&d, 1); if (err != ESP_OK) return err;
    err = lcd_spi_write_command(0xB2); if (err != ESP_OK) return err;
    uint8_t b2[5] = {0x0C, 0x0C, 0x00, 0x33, 0x33};
    err = lcd_spi_write_data(b2, 5); if (err != ESP_OK) return err;
    err = lcd_spi_write_command(0xB7); if (err != ESP_OK) return err;
    d = 0x35; err = lcd_spi_write_data(&d, 1); if (err != ESP_OK) return err;
    err = lcd_spi_write_command(0xBB); if (err != ESP_OK) return err;
    d = 0x35; err = lcd_spi_write_data(&d, 1); if (err != ESP_OK) return err;
    err = lcd_spi_write_command(0xC0); if (err != ESP_OK) return err;
    d = 0x2C; err = lcd_spi_write_data(&d, 1); if (err != ESP_OK) return err;
    err = lcd_spi_write_command(0xC2); if (err != ESP_OK) return err;
    d = 0x01; err = lcd_spi_write_data(&d, 1); if (err != ESP_OK) return err;
    err = lcd_spi_write_command(0xC3); if (err != ESP_OK) return err;
    d = 0x13; err = lcd_spi_write_data(&d, 1); if (err != ESP_OK) return err;
    err = lcd_spi_write_command(0xC4); if (err != ESP_OK) return err;
    d = 0x20; err = lcd_spi_write_data(&d, 1); if (err != ESP_OK) return err;
    err = lcd_spi_write_command(0xC6); if (err != ESP_OK) return err;
    d = 0x0F; err = lcd_spi_write_data(&d, 1); if (err != ESP_OK) return err;
    err = lcd_spi_write_command(0xD0); if (err != ESP_OK) return err;
    uint8_t d0[2] = {0xA4, 0xA1};
    err = lcd_spi_write_data(d0, 2); if (err != ESP_OK) return err;
    err = lcd_spi_write_command(0xD6); if (err != ESP_OK) return err;
    d = 0xA1; err = lcd_spi_write_data(&d, 1); if (err != ESP_OK) return err;

    /* Гамма-кривые */
    err = lcd_spi_write_command(0xE0); if (err != ESP_OK) return err;
    uint8_t e0[14] = {0xF0, 0x00, 0x04, 0x04, 0x04, 0x05, 0x29, 0x33, 0x3E, 0x38, 0x12, 0x12, 0x28, 0x30};
    err = lcd_spi_write_data(e0, 14); if (err != ESP_OK) return err;
    err = lcd_spi_write_command(0xE1); if (err != ESP_OK) return err;
    uint8_t e1[14] = {0xF0, 0x07, 0x0A, 0x0D, 0x0B, 0x07, 0x28, 0x33, 0x3E, 0x36, 0x14, 0x14, 0x29, 0x32};
    err = lcd_spi_write_data(e1, 14); if (err != ESP_OK) return err;

    /* Display Inversion On */
    err = lcd_spi_write_command(0x21); if (err != ESP_OK) return err;
    /* Sleep Out */
    err = lcd_spi_write_command(0x11); if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(120));

    /* Display On */
    err = lcd_spi_write_command(0x29); if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(100));

    return ESP_OK;
}

/* ---------- Публичный API ---------- */

/* Заливка экрана одним цветом (RGB565) ПОЛОСАМИ по 40 строк,
 * чтобы не превышать аппаратный лимит SPI (16KB) */
static void lcd_fill_screen(uint16_t color)
{
    size_t stripe_w = LCD_WIDTH;          /* 320 */
    size_t stripe_h = 40;                 /* строк за раз */
    size_t px = stripe_w * stripe_h;      /* 6880 пикселей */
    uint16_t *buf = (uint16_t *)heap_caps_malloc(px * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!buf) {
        ESP_LOGE(TAG, "fill: no DMA mem");
        return;
    }
    for (size_t i = 0; i < px; i++) {
        buf[i] = color;
    }

    for (uint16_t y = 0; y < LCD_HEIGHT; y += stripe_h) {
        uint16_t h = (y + stripe_h <= LCD_HEIGHT) ? stripe_h : (LCD_HEIGHT - y);
        uint16_t x1 = LCD_OFFSET_X;
        uint16_t x2 = LCD_OFFSET_X + LCD_WIDTH - 1;
        uint16_t y1 = LCD_OFFSET_Y + y;
        uint16_t y2 = LCD_OFFSET_Y + y + h - 1;

        esp_err_t err = lcd_spi_write_command(0x2A);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "fill column command y=%u err=%d", y, err);
            continue;
        }
        uint8_t col[4] = { (uint8_t)(x1 >> 8), (uint8_t)(x1 & 0xFF), (uint8_t)(x2 >> 8), (uint8_t)(x2 & 0xFF) };
        err = lcd_spi_write_data(col, 4);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "fill column data y=%u err=%d", y, err);
            continue;
        }

        err = lcd_spi_write_command(0x2B);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "fill row command y=%u err=%d", y, err);
            continue;
        }
        uint8_t row[4] = { (uint8_t)(y1 >> 8), (uint8_t)(y1 & 0xFF), (uint8_t)(y2 >> 8), (uint8_t)(y2 & 0xFF) };
        err = lcd_spi_write_data(row, 4);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "fill row data y=%u err=%d", y, err);
            continue;
        }

        err = lcd_spi_write_command(0x2C);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "fill memory-write command y=%u err=%d", y, err);
            continue;
        }
        lcd_dc_control(true);

        spi_transaction_t t = {
            .length = stripe_w * h * 16,
            .tx_buffer = buf,
        };
        esp_err_t e = spi_device_polling_transmit(spi_handle, &t);
        if (e != ESP_OK) ESP_LOGE(TAG, "fill stripe y=%u err=%d", y, e);
    }
    heap_caps_free(buf);
}

esp_err_t display_init(void)
{
    ESP_LOGI(TAG, "Initializing SPI bus for LCD");

    spi_bus_config_t bus_cfg = {};
    bus_cfg.mosi_io_num = (gpio_num_t)LCD_PIN_MOSI;
    bus_cfg.miso_io_num = -1;
    bus_cfg.sclk_io_num = (gpio_num_t)LCD_PIN_SCLK;
    bus_cfg.quadwp_io_num = -1;
    bus_cfg.quadhd_io_num = -1;
    bus_cfg.max_transfer_sz = LCD_WIDTH * 40 * sizeof(uint16_t); /* 172*40*2 = 13760 байт */
    esp_err_t err = spi_bus_initialize(LCD_HOST_SPI, &bus_cfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SPI bus initialization failed: %d", err);
        return err;
    }

    spi_device_interface_config_t dev_cfg = {};
    dev_cfg.mode = 0;
    dev_cfg.clock_speed_hz = 40 * 1000 * 1000;  /* 40 MHz */
    dev_cfg.spics_io_num = (gpio_num_t)LCD_PIN_CS;
    dev_cfg.queue_size = 7;
    dev_cfg.flags = SPI_DEVICE_HALFDUPLEX;
    err = spi_bus_add_device(LCD_HOST_SPI, &dev_cfg, &spi_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SPI device initialization failed: %d", err);
        return err;
    }

    /* GPIO: DC, RST (BL управляется через LEDC отдельно) */
    gpio_config_t io_conf = {};
    io_conf.intr_type = GPIO_INTR_DISABLE;
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pin_bit_mask = (1ULL << LCD_PIN_DC) | (1ULL << LCD_PIN_RST);
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
    err = gpio_config(&io_conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GPIO configuration failed: %d", err);
        return err;
    }

    /* Сброс дисплея */
    gpio_set_level((gpio_num_t)LCD_PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level((gpio_num_t)LCD_PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(100));

    /* Инициализация контроллера */
    err = lcd_init_commands();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ST7789 initialization failed: %d", err);
        return err;
    }

    /* Яркость 50% */
    err = display_backlight_set(LCD_BACKLIGHT_BRIGHTNESS);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Backlight initialization failed: %d", err);
        return err;
    }

    ESP_LOGI(TAG, "LCD initialized successfully");
    return ESP_OK;
}

esp_err_t display_backlight_set(uint8_t brightness)
{
    static bool ledc_initialized = false;
    static ledc_channel_config_t ledc_conf = {
        .gpio_num   = (gpio_num_t)LCD_PIN_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel    = LEDC_CHANNEL_0,
        .intr_type  = LEDC_INTR_DISABLE,
        .timer_sel  = LEDC_TIMER_0,
        .duty       = brightness,
        .hpoint     = 0,
        /* .flags.output_invert = 0 */
    };

    if (!ledc_initialized) {
        ledc_timer_config_t ledc_timer = {
            .speed_mode      = LEDC_LOW_SPEED_MODE,
            .duty_resolution = LEDC_TIMER_8_BIT,
            .timer_num       = LEDC_TIMER_0,
            .freq_hz         = 1000,
            .clk_cfg         = LEDC_AUTO_CLK,
        };
        esp_err_t err = ledc_timer_config(&ledc_timer);
        if (err != ESP_OK) return err;

        err = ledc_channel_config(&ledc_conf);
        if (err != ESP_OK) return err;
        ledc_initialized = true;
    }

    /* Обновляем duty без повторного конфигурирования пина */
    esp_err_t err = ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, brightness);
    if (err != ESP_OK) return err;
    err = ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    if (err != ESP_OK) return err;
    return ESP_OK;
}

/* ---------- Flush callback для LVGL v8 ---------- */

void display_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_p)
{
    esp_err_t err;
    uint16_t w = area->x2 - area->x1 + 1;
    uint16_t h = area->y2 - area->y1 + 1;
    size_t size = w * h * sizeof(lv_color_t);

    uint16_t x1 = area->x1 + LCD_OFFSET_X;
    uint16_t x2 = area->x2 + LCD_OFFSET_X;
    uint16_t y1 = area->y1 + LCD_OFFSET_Y;
    uint16_t y2 = area->y2 + LCD_OFFSET_Y;

    /* Column Address Set (с учётом offset X) */
    err = lcd_spi_write_command(0x2A);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Flush column command failed: %d", err);
        lv_disp_flush_ready(drv);
        return;
    }
    uint8_t col[4] = {
        (uint8_t)(x1 >> 8), (uint8_t)(x1 & 0xFF),
        (uint8_t)(x2 >> 8), (uint8_t)(x2 & 0xFF),
    };
    err = lcd_spi_write_data(col, 4);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Flush column data failed: %d", err);
        lv_disp_flush_ready(drv);
        return;
    }

    /* Row Address Set */
    err = lcd_spi_write_command(0x2B);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Flush row command failed: %d", err);
        lv_disp_flush_ready(drv);
        return;
    }
    uint8_t row[4] = {
        (uint8_t)(y1 >> 8), (uint8_t)(y1 & 0xFF),
        (uint8_t)(y2 >> 8), (uint8_t)(y2 & 0xFF),
    };
    err = lcd_spi_write_data(row, 4);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Flush row data failed: %d", err);
        lv_disp_flush_ready(drv);
        return;
    }

    /* Memory Write */
    err = lcd_spi_write_command(0x2C);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Flush memory-write command failed: %d", err);
        lv_disp_flush_ready(drv);
        return;
    }
    lcd_dc_control(true);

    /* Отправляем пиксели одним транзактом */
    spi_transaction_t t = {
        .length = size * 8,
        .tx_buffer = (uint8_t *)color_p,
    };
    err = spi_device_polling_transmit(spi_handle, &t);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Flush pixel transfer failed: %d", err);
    }

    lv_disp_flush_ready(drv);
}
