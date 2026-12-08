#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "esp_timer.h"
#include "light.h"
#include "node.h"
#include "protocol.h"
#include "vscp-class.h"
#include "vscp-type.h"

#define STD(address) (UINT32_C(0xffffff00) + (address))

_Static_assert(VSCP_DATA_MAX == VSCP_MAX_DATA, "Transport and firmware frame sizes differ");

static uint32_t milliseconds(vscp_frmw2_firmware_context_t *ctx)
{
    (void)ctx;
    return esp_timer_get_time() / 1000;
}

static uint64_t timestamp(vscp_frmw2_firmware_context_t *ctx)
{
    (void)ctx;
    return esp_timer_get_time();
}

static int event_time(vscp_frmw2_firmware_context_t *ctx, vscp_event_t *event)
{
    (void)ctx;
    struct timeval now;
    gettimeofday(&now, NULL);
    if (now.tv_sec >= 1700000000) {
        event->timestamp_ns = (uint64_t)now.tv_sec * UINT64_C(1000000000)
                            + (uint64_t)now.tv_usec * 1000;
    }
    return VSCP_ERROR_SUCCESS;
}

static int send_event(vscp_frmw2_firmware_context_t *ctx, vscp_event_t *event)
{
    // The core's generic capabilities frame advertises an inbound TCP server and DM.
    // This outbound-only sensor implements neither of those capabilities.
    if (event->vscp_class == VSCP_CLASS2_PROTOCOL &&
        event->vscp_type == VSCP2_TYPE_PROTOCOL_HIGH_END_SERVER_CAPS) {
        return VSCP_ERROR_SUCCESS;
    }
    protocol_t *p = ctx->puserdata;
    if (p->send_failed || !p->send(p->transport, event)) {
        p->send_failed = true;
        return VSCP_ERROR_COMMUNICATION;
    }
    return VSCP_ERROR_SUCCESS;
}

static int read_register(vscp_frmw2_firmware_context_t *ctx, uint16_t page,
                         uint32_t address, uint8_t *value)
{
    // Level II application registers have absolute addresses.
    (void)page;
    protocol_t *p = ctx->puserdata;
    *value = address < sizeof(p->app) ? p->app[address] : 0;
    return VSCP_ERROR_SUCCESS;
}

static int write_register(vscp_frmw2_firmware_context_t *ctx, uint16_t page,
                          uint32_t address, uint8_t value)
{
    (void)page;
    protocol_t *p = ctx->puserdata;
    if (address < p->write_address || address - p->write_address >= p->write_count) {
        return VSCP_ERROR_READ_ONLY;
    }
    const size_t offset = address - p->write_address;
    p->staged[offset] = value;
    if (offset + 1 == p->write_count) {
        node_write_config(p->write_address, p->staged, p->write_count);
        node_read(0, p->app, sizeof(p->app));
    }
    return VSCP_ERROR_SUCCESS;
}

static int standard_changed(vscp_frmw2_firmware_context_t *ctx, uint32_t reg)
{
    protocol_t *p = ctx->puserdata;
    if (reg == VSCP_STD_REGISTER_USER_ID) {
        p->user_id_changed = true;
    }
    return VSCP_ERROR_SUCCESS;
}

static int restore_defaults(vscp_frmw2_firmware_context_t *ctx)
{
    node_restore_defaults();
    node_get_user_id(ctx->userId);
    return VSCP_ERROR_SUCCESS;
}

static const vscp_frmw2_ops_t ops = {
    .get_milliseconds = milliseconds,
    .get_timestamp = timestamp,
    .set_event_time = event_time,
    .send_event = send_event,
    .read_reg = read_register,
    .write_reg = write_register,
    .stdreg_change = standard_changed,
    .restore_defaults = restore_defaults
};

bool protocol_connect(protocol_t *p, bool (*send)(void *, const vscp_event_t *),
                      void *transport, const uint8_t guid[16], const char *mdf_url,
                      const char *version, bool ota_enabled)
{
    memset(p, 0, sizeof(*p));
    p->send = send;
    p->transport = transport;
    p->core.ops = &ops;
    p->core.puserdata = p;
    p->core.level = VSCP_LEVEL2;
    p->core.nickname = UINT16_MAX;
    p->core.bootloader_algorithm = ota_enabled ? 0xf0 : 0xff;
    memcpy(p->core.guid, guid, sizeof(p->core.guid));
    memcpy(p->core.mdfurl, mdf_url, strnlen(mdf_url, sizeof(p->core.mdfurl)));
    memcpy(p->core.deviceName, "ESP32 LDR", sizeof("ESP32 LDR"));
    node_get_user_id(p->core.userId);

    unsigned major = 0, minor = 0, patch = 0;
    sscanf(version, "%u.%u.%u", &major, &minor, &patch);
    p->core.firmware_major_version = major;
    p->core.firmware_minor_version = minor;
    p->core.firmware_sub_minor_version = patch;
    return vscp_frmw2_init(&p->core) == VSCP_ERROR_SUCCESS && !p->send_failed;
}

bool protocol_announce(protocol_t *p)
{
    return vscp_frmw2_send_heartbeat(&p->core) == VSCP_ERROR_SUCCESS;
}

static int register_request(protocol_t *p, const vscp_event_t *event)
{
    const bool read = event->vscp_type == VSCP2_TYPE_PROTOCOL_READ_REGISTER;
    const uint8_t *data = event->pdata;
    if ((read ? event->sizeData != 22 : event->sizeData < 21) ||
        memcmp(data, p->core.guid, 16) != 0) {
        return VSCP_ERROR_SUCCESS;
    }
    const uint32_t address = ((uint32_t)data[16] << 24) | ((uint32_t)data[17] << 16) |
                             ((uint32_t)data[18] << 8) | data[19];
    const uint16_t count = read ? ((uint16_t)data[20] << 8) | data[21] : event->sizeData - 20;
    if (!count || count > VSCP_MAX_DATA - 4 || (uint32_t)(count - 1) > UINT32_MAX - address) {
        return VSCP_ERROR_SUCCESS;
    }

    node_read(0, p->app, sizeof(p->app));
    const uint32_t last = address + count - 1;
    const bool alarm = address <= STD(VSCP_STD_REGISTER_ALARM_STATUS) && last >= STD(VSCP_STD_REGISTER_ALARM_STATUS);
    const bool errors = address <= STD(VSCP_STD_REGISTER_ERROR_COUNTER) && last >= STD(VSCP_STD_REGISTER_ERROR_COUNTER);
    if (!read && address == STD(VSCP_STD_REGISTER_ERROR_COUNTER) && count == 1) {
        node_set_error_count(data[20]);
    }
    if (alarm || errors) {
        // Preserve the node's cumulative counter even when the core clears its copy.
        node_get_diagnostics(alarm ? &p->core.alarm_status : NULL,
                             errors ? &p->core.errorCounter : NULL, read);
    }
    if (read) {
        return vscp_frmw2_handle_protocol_event(&p->core, event);
    }

    // One callback per byte. The last callback commits a complete application block
    // before the firmware core generates its readback.
    if (address < REG_CONFIG_COUNT && count <= REG_CONFIG_COUNT - address) {
        p->write_address = address;
        p->write_count = count;
        const int rv = vscp_frmw2_handle_protocol_event(&p->core, event);
        p->write_count = 0;
        return rv;
    }

    if (address >= STD(VSCP_STD_REGISTER_USER_ID) && address < STD(VSCP_STD_REGISTER_USER_ID + 5) &&
        count <= STD(VSCP_STD_REGISTER_USER_ID + 5) - address) {
        // Run the core's standard-register writes and commit all changed ID bytes together.
        p->user_id_changed = false;
        for (uint16_t i = 0; i < count; ++i) {
            vscp_frmw2_write_reg(&p->core, address + i, data[20 + i]);
        }
        if (p->user_id_changed) {
            node_set_user_id(p->core.userId);
            node_get_user_id(p->core.userId);
        }
        return vscp_frmw2_vscp2_register_read(&p->core, address, count);
    }

    if (address == STD(VSCP_STD_REGISTER_NODE_RESET) && count == 1) {
        const bool armed = p->reset_armed;
        p->reset_armed = data[20] == 0x55;
        if (p->reset_armed || (armed && data[20] == 0xaa)) {
            return vscp_frmw2_handle_protocol_event(&p->core, event);
        }
    }

    // Reject writes to read-only registers and writes spanning distinct regions.
    return vscp_frmw2_vscp2_register_read(&p->core, address, count);
}

bool protocol_receive(protocol_t *p, vscp_event_t *event)
{
    if (event->vscp_class == VSCP_CLASS2_PROTOCOL &&
        (event->vscp_type == VSCP2_TYPE_PROTOCOL_READ_REGISTER ||
         event->vscp_type == VSCP2_TYPE_PROTOCOL_WRITE_REGISTER)) {
        return register_request(p, event) == VSCP_ERROR_SUCCESS;
    } else if (event->vscp_class == VSCP_CLASS1_PROTOCOL &&
               event->vscp_type == VSCP_TYPE_PROTOCOL_WHO_IS_THERE) {
        vscp_frmw2_handle_protocol_event(&p->core, event);
    }
    return !p->send_failed;
}

bool protocol_condition(protocol_t *p, bool active, uint8_t index,
                        uint8_t zone, uint8_t subzone)
{
    vscp_event_t event = {0};
    if (vscp_frmw2_setup_event(&p->core, &event, 3) != VSCP_ERROR_SUCCESS) {
        return false;
    }
    event.vscp_class = VSCP_CLASS1_INFORMATION;
    event.vscp_type = active ? VSCP_TYPE_INFORMATION_ON : VSCP_TYPE_INFORMATION_OFF;
    event.pdata[0] = index;
    event.pdata[1] = zone;
    event.pdata[2] = subzone;
    const int rv = send_event(&p->core, &event);
    free(event.pdata);
    return rv == VSCP_ERROR_SUCCESS;
}
