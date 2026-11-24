#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VL53L1X_I2C_ADDR 0x29

esp_err_t vl53l1x_init(void);
esp_err_t vl53l1x_read_mm(uint16_t *distance_mm);
bool vl53l1x_is_valid(void);

#ifdef __cplusplus
}
#endif
