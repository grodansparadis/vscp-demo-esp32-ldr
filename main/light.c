#include "light.h"

const uint8_t light_defaults[REG_CONFIG_COUNT] = {25, 75, 5, 3, 0, 0};

bool light_config_valid(const uint8_t c[REG_CONFIG_COUNT])
{
    return c[REG_HIGH] <= 100 && c[REG_HYST] >= 1 && c[REG_HYST] <= 50 &&
           c[REG_LOW] + 2 * c[REG_HYST] <= c[REG_HIGH] &&
           c[REG_DEBOUNCE] >= 1 && c[REG_DEBOUNCE] <= 50;
}

void light_step(light_state_t *s, const uint8_t c[REG_CONFIG_COUNT], uint8_t percent)
{
    const int low = c[REG_LOW];
    const int high = c[REG_HIGH];
    const int h = c[REG_HYST];
    const bool transition[] = {
        (s->active & DARK) ? percent >= low + h : percent <= low,
        (s->active & BRIGHT) ? percent <= high - h : percent >= high
    };

    for (unsigned i = 0; i < 2; ++i) {
        if (!transition[i]) {
            s->streak[i] = 0;
        } else if (++s->streak[i] >= c[REG_DEBOUNCE]) {
            s->active ^= 1U << i;
            s->streak[i] = 0;
        }
    }
}
