/*
 * vl53l1x.c — Standalone ESP-IDF Driver for VL53L1X (No ST ULD required)
 * Configured for: Long Mode (up to 4m), 100ms Timing Budget, 500ms Inter-Measurement
 */
#include <string.h>
#include "vl53l1x.h"
#include "config.h"
#include "esp_log.h"
#include "driver/i2c.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "vl53l1x";

#ifndef I2C_MASTER_SDA_GPIO
#define I2C_MASTER_SDA_GPIO GPIO_NUM_21
#endif
#ifndef I2C_MASTER_SCL_GPIO
#define I2C_MASTER_SCL_GPIO GPIO_NUM_22
#endif

#define I2C_PORT I2C_NUM_0
#define I2C_ADDR VL53L1X_I2C_ADDR

static bool s_valid = false;

/* --- Standard Default Configuration Array (Registers 0x002D to 0x0087) --- */
static const uint8_t VL53L1X_DEFAULT_CONFIGURATION[] = {
    0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x02, 0x08, 0x00, 0x08, 0x10, 0x01,
    0x01, 0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x0F, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x20, 0x0b, 0x00, 0x00, 0x02, 0x0a, 0x21, 0x00, 0x00, 0x05, 0x00,
    0x00, 0x00, 0x00, 0xc8, 0x00, 0x00, 0x38, 0xff, 0x01, 0x00, 0x08, 0x00,
    0x00, 0x01, 0xcc, 0x0f, 0x01, 0xf1, 0x0d, 0x01, 0x68, 0x00, 0x80, 0x08,
    0xb8, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x89, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x0f, 0x0d, 0x0e, 0x0e, 0x00, 0x00, 0x02, 0xc7, 0xff,
    0x9B, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00
};

/* --- Low-Level I2C Helpers --- */
static esp_err_t write_multi(uint16_t reg, const uint8_t *data, size_t len)
{
    uint8_t buf[128];
    if (len + 2 > sizeof(buf)) return ESP_ERR_INVALID_SIZE;
    buf[0] = (uint8_t)(reg >> 8);
    buf[1] = (uint8_t)(reg & 0xFF);
    memcpy(&buf[2], data, len);
    return i2c_master_write_to_device(I2C_PORT, I2C_ADDR, buf, len + 2, pdMS_TO_TICKS(100));
}

static esp_err_t write_byte(uint16_t reg, uint8_t val)
{
    return write_multi(reg, &val, 1);
}

static esp_err_t write_word(uint16_t reg, uint16_t val)
{
    uint8_t buf[2] = { (uint8_t)(val >> 8), (uint8_t)(val & 0xFF) };
    return write_multi(reg, buf, 2);
}

static esp_err_t read_multi(uint16_t reg, uint8_t *data, size_t len)
{
    uint8_t r[2] = { (uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF) };
    return i2c_master_write_read_device(I2C_PORT, I2C_ADDR, r, 2, data, len, pdMS_TO_TICKS(100));
}

static esp_err_t read_byte(uint16_t reg, uint8_t *val)
{
    return read_multi(reg, val, 1);
}

static esp_err_t read_word(uint16_t reg, uint16_t *val)
{
    uint8_t buf[2] = { 0, 0 };
    esp_err_t err = read_multi(reg, buf, 2);
    if (err == ESP_OK) *val = ((uint16_t)buf[0] << 8) | buf[1];
    return err;
}

/* --- Application Interface --- */
esp_err_t vl53l1x_init(void)
{
#ifndef SENSOR_BME280
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = I2C_MASTER_SDA_GPIO,
        .scl_io_num = I2C_MASTER_SCL_GPIO,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = 400000,
    };
    i2c_param_config(I2C_PORT, &conf);
    i2c_driver_install(I2C_PORT, I2C_MODE_MASTER, 0, 0, 0);
#endif

    uint16_t model_id = 0;
    if (read_word(0x010F, &model_id) != ESP_OK || model_id != 0xEACC) {
        ESP_LOGE(TAG, "VL53L1X not found (ID=0x%04X)", model_id);
        return ESP_ERR_NOT_FOUND;
    }

    uint8_t boot_state = 0;
    int timeout = 50;
    while ((boot_state & 0x01) == 0 && timeout > 0) {
        read_byte(0x00E5, &boot_state);
        vTaskDelay(pdMS_TO_TICKS(10));
        timeout--;
    }
    if (timeout == 0) return ESP_ERR_TIMEOUT;

    esp_err_t err = write_multi(0x002D, VL53L1X_DEFAULT_CONFIGURATION, sizeof(VL53L1X_DEFAULT_CONFIGURATION));
    if (err != ESP_OK) return err;

    // Initialer Kalibrierungs-Zyklus
    write_byte(0x0087, 0x40);
    uint8_t status = 0;
    timeout = 50;
    while ((status & 0x01) == 0 && timeout > 0) {
        read_byte(0x0031, &status);
        vTaskDelay(pdMS_TO_TICKS(10));
        timeout--;
    }
    write_byte(0x0086, 0x01);
    write_byte(0x0087, 0x00);
    write_byte(0x0008, 0x09);
    write_byte(0x000B, 0x00);

    // Long Mode (bis 4m) & 100ms Timing Budget
    write_byte(0x0014, 0x0F);   // PHASECAL_CONFIG__TIMEOUT_MACROP
    write_byte(0x0060, 0x09);   // RANGE_CONFIG__VCSEL_PERIOD_A
    write_byte(0x0063, 0x07);   // RANGE_CONFIG__VCSEL_PERIOD_B
    write_byte(0x0069, 0x78);   // RANGE_CONFIG__VALID_PHASE_HIGH
    write_word(0x0078, 0x0B09); // SD_CONFIG__WOI_SD0 / SD1
    write_word(0x007A, 0x0A0A); // SD_CONFIG__INITIAL_PHASE_SD0 / SD1
    write_word(0x005E, 0x02AD); // RANGE_CONFIG__TIMEOUT_MACROP_A_HI (100ms)
    write_word(0x0061, 0x02C6); // RANGE_CONFIG__TIMEOUT_MACROP_B_HI (100ms)

    // Inter-Measurement Period auf 500ms setzen
    uint16_t clock_pll = 0;
    read_word(0x00DE, &clock_pll);
    clock_pll &= 0x03FF;
    uint32_t inter_meas = (uint32_t)((float)clock_pll * 500.0f * 1.075f);
    uint8_t im_bytes[4] = {
        (uint8_t)(inter_meas >> 24),
        (uint8_t)(inter_meas >> 16),
        (uint8_t)(inter_meas >> 8),
        (uint8_t)(inter_meas & 0xFF)
    };
    write_multi(0x006C, im_bytes, 4);

    // Kontinuierliche Messung starten
    write_byte(0x0086, 0x01);
    write_byte(0x0087, 0x40);

    s_valid = true;
    ESP_LOGI(TAG, "VL53L1X initialized (Long Mode, 100ms, inter_meas=%lu)", (unsigned long)inter_meas);
    return ESP_OK;
}

esp_err_t vl53l1x_read_mm(uint16_t *distance_mm)
{
    if (!s_valid || !distance_mm) return ESP_ERR_INVALID_STATE;

    uint8_t data_ready = 0;
    if (read_byte(0x0031, &data_ready) != ESP_OK) return ESP_FAIL;

    uint8_t gpio_hv_mux = 0;
    read_byte(0x0030, &gpio_hv_mux);
    uint8_t int_pol = (gpio_hv_mux & 0x10) >> 4;

    if ((data_ready & 0x01) == int_pol) {
        return ESP_ERR_NOT_FINISHED;
    }

    uint8_t range_status = 0;
    uint16_t dist = 0;
    read_byte(0x0089, &range_status);
    read_word(0x0096, &dist);

    // Interrupt löschen für die nächste Messung
    write_byte(0x0086, 0x01);

    // Status 9 = gültige Messung
    if ((range_status & 0x1F) != 9) {
        *distance_mm = 0xFFFF;
        return ESP_ERR_INVALID_RESPONSE;
    }

    *distance_mm = dist;
    return ESP_OK;
}

bool vl53l1x_is_valid(void)
{
    return s_valid;
}
