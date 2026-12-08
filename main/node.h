#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#define WIFI_READY BIT0
#define VSCP_DATA_MAX 512

typedef struct {
    uint8_t status;
    uint8_t zone;
    uint8_t subzone;
} node_status_t;

extern EventGroupHandle_t network_flags;
extern uint8_t node_guid[16];

void node_begin_events(void);
void node_end_events(void);
bool node_next_event(node_status_t *snapshot);
void node_read(uint32_t address, uint8_t *out, size_t count);
void node_write_config(uint32_t address, const uint8_t *in, size_t count);
void node_get_user_id(uint8_t out[5]);
void node_set_user_id(const uint8_t in[5]);
void node_restore_defaults(void);
void node_get_diagnostics(uint8_t *alarm_status, uint8_t *error_count, bool clear_alarm);
void node_set_error_count(uint8_t value);
void link_task(void *arg);
void ota_confirm(bool healthy);
void ota_task(void *arg);
