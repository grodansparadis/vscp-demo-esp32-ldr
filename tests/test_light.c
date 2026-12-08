#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "light.h"

static void repeat(light_state_t *state, const uint8_t *config, uint8_t percent, unsigned n)
{
    while (n--) {
        light_step(state, config, percent);
    }
}

int main(void)
{
    uint8_t config[REG_CONFIG_COUNT];
    memcpy(config, light_defaults, sizeof(config));
    assert(light_config_valid(config));
    light_state_t state = {0};

    repeat(&state, config, 25, 2);
    assert(state.active == 0);
    light_step(&state, config, 26);
    repeat(&state, config, 25, 2);
    assert(state.active == 0);
    light_step(&state, config, 25);
    assert(state.active == DARK);
    repeat(&state, config, 29, 10);
    assert(state.active == DARK);
    repeat(&state, config, 30, 3);
    assert(state.active == 0);
    repeat(&state, config, 75, 3);
    assert(state.active == BRIGHT);
    repeat(&state, config, 71, 10);
    assert(state.active == BRIGHT);
    repeat(&state, config, 70, 3);
    assert(state.active == 0);

    repeat(&state, config, 100, 3);
    repeat(&state, config, 0, 3);
    assert(state.active == DARK);
    repeat(&state, config, 100, 3);
    assert(state.active == BRIGHT);

    config[REG_DEBOUNCE] = 0;
    assert(!light_config_valid(config));
    config[REG_DEBOUNCE] = 50;
    config[REG_HYST] = 26;
    assert(!light_config_valid(config));
    config[REG_HYST] = 25;
    assert(light_config_valid(config));
    repeat(&state, config, 0, 49);
    assert(state.active == BRIGHT);
    light_step(&state, config, 0);
    assert(state.active == DARK);
    config[REG_LOW] = 255;
    assert(!light_config_valid(config));
    puts("Threshold, hysteresis, debounce and config tests passed");
}
