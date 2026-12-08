#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    REG_LOW, REG_HIGH, REG_HYST, REG_DEBOUNCE, REG_ZONE, REG_SUBZONE,
    REG_CONFIG_COUNT, REG_PERCENT = 0x10, REG_RAW_MSB, REG_RAW_LSB, REG_STATUS
};

enum { DARK = 1, BRIGHT = 2, SAMPLE_VALID = 4 };

typedef struct {
    uint8_t active;
    uint8_t streak[2];
} light_state_t;

extern const uint8_t light_defaults[REG_CONFIG_COUNT];
bool light_config_valid(const uint8_t config[REG_CONFIG_COUNT]);
void light_step(light_state_t *state, const uint8_t config[REG_CONFIG_COUNT],
                uint8_t percent);
