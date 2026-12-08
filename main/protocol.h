#pragma once

#include <stdbool.h>
#include "light.h"
#include "vscp.h"
#include "vscp-firmware-level2.h"

typedef struct {
    vscp_frmw2_firmware_context_t core;
    bool (*send)(void *, const vscp_event_t *);
    void *transport;
    bool send_failed;
    bool reset_armed;
    bool user_id_changed;
    uint32_t write_address;
    uint8_t write_count;
    uint8_t staged[REG_CONFIG_COUNT];
    uint8_t app[REG_STATUS + 1];
} protocol_t;

bool protocol_connect(protocol_t *protocol, bool (*send)(void *, const vscp_event_t *),
                      void *transport, const uint8_t guid[16], const char *mdf_url,
                      const char *version, bool ota_enabled);
bool protocol_receive(protocol_t *protocol, vscp_event_t *event);
bool protocol_announce(protocol_t *protocol);
bool protocol_condition(protocol_t *protocol, bool active, uint8_t index,
                        uint8_t zone, uint8_t subzone);
