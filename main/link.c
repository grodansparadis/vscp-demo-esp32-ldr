#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

#include "light.h"
#include "node.h"
#include "protocol.h"

#define LINE_SIZE 2304
#define LINK_TIMEOUT 4

static const char *TAG = "vscp";

typedef struct {
    int fd;
    size_t cursor;
    size_t end;
    char buffer[512];
    char line[LINE_SIZE];
    char command[LINE_SIZE];
    char guid[48];
} link_t;

static bool receive_line(link_t *link)
{
    size_t len = 0;
    const int64_t deadline = esp_timer_get_time() + LINK_TIMEOUT * INT64_C(1000000);
    while (esp_timer_get_time() < deadline) {
        if (link->cursor == link->end) {
            const ssize_t n = recv(link->fd, link->buffer, sizeof(link->buffer), 0);
            if (n <= 0) {
                return false;
            }
            link->cursor = 0;
            link->end = n;
        }
        const char ch = link->buffer[link->cursor++];
        if (ch == '\n') {
            if (len && link->line[len - 1] == '\r') {
                --len;
            }
            link->line[len] = '\0';
            return true;
        }
        if (!ch || len == sizeof(link->line) - 1) {
            return false;
        }
        link->line[len++] = ch;
    }
    return false;
}

static bool send_text(link_t *link, const char *text)
{
    size_t left = strlen(text);
    while (left) {
        const ssize_t n = send(link->fd, text, left, 0);
        if (n <= 0) {
            return false;
        }
        text += n;
        left -= n;
    }
    return true;
}

static bool is_ok(const char *line)
{
    return strncmp(line, "+OK", 3) == 0 &&
           (!line[3] || isspace((unsigned char)line[3]));
}

static bool run(link_t *link, const char *text)
{
    return send_text(link, text) && receive_line(link) && is_ok(link->line);
}

static bool authenticate(link_t *link)
{
    return receive_line(link) && is_ok(link->line) &&
           run(link, "USER " CONFIG_LDR_VSCP_USER "\r\n") &&
           run(link, "PASS " CONFIG_LDR_VSCP_PASSWORD "\r\n");
}

static int dial(void)
{
    const struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *result = NULL;
    char port[6];
    snprintf(port, sizeof(port), "%u", (unsigned)CONFIG_LDR_VSCP_PORT);
    if (getaddrinfo(CONFIG_LDR_VSCP_HOST, port, &hints, &result)) {
        return -1;
    }
    int fd = -1;
    for (const struct addrinfo *addr = result; addr; addr = addr->ai_next) {
        fd = socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
        if (fd < 0) {
            continue;
        }
        if (fcntl(fd, F_SETFL, O_NONBLOCK) == 0) {
            int rc = connect(fd, addr->ai_addr, addr->ai_addrlen);
            if (rc < 0 && errno == EINPROGRESS) {
                fd_set writable;
                FD_ZERO(&writable);
                FD_SET(fd, &writable);
                struct timeval wait = {.tv_sec = LINK_TIMEOUT};
                int error = 0;
                socklen_t len = sizeof(error);
                rc = (select(fd + 1, NULL, &writable, NULL, &wait) == 1 &&
                      getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) == 0 &&
                      error == 0) ? 0 : -1;
            }
            const struct timeval timeout = {.tv_sec = LINK_TIMEOUT};
            if (rc == 0 && fcntl(fd, F_SETFL, 0) == 0 &&
                setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0) {
                break;
            }
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(result);
    return fd;
}

static bool send_wire_event(void *transport, const vscp_event_t *event)
{
    link_t *link = transport;
    int pos = snprintf(link->command, sizeof(link->command),
                       "SEND %u,%u,%u,0,,%" PRIu64 ",%s",
                       event->head, event->vscp_class, event->vscp_type,
                       event->timestamp_ns, link->guid);
    for (size_t i = 0; i < event->sizeData; ++i) {
        pos += snprintf(link->command + pos, sizeof(link->command) - pos, ",%u", event->pdata[i]);
    }
    memcpy(link->command + pos, "\r\n", 3);
    return run(link, link->command);
}

static bool number(const char *token, unsigned max, unsigned *out)
{
    if (!token) {
        return false;
    }
    while (isspace((unsigned char)*token)) {
        ++token;
    }
    if (!isdigit((unsigned char)*token)) {
        return false;
    }
    const int base = token[0] == '0' && (token[1] == 'x' || token[1] == 'X') ? 16 : 10;
    char *end;
    errno = 0;
    const unsigned long value = strtoul(token, &end, base);
    while (isspace((unsigned char)*end)) {
        ++end;
    }
    if (errno || *end || value > max) {
        return false;
    }
    *out = value;
    return true;
}

static bool parse_event(char *line, vscp_event_t *event)
{
    unsigned cls, type;
    strsep(&line, ",");
    if (!number(strsep(&line, ","), UINT16_MAX, &cls) ||
        !number(strsep(&line, ","), UINT16_MAX, &type)) {
        return false;
    }
    if (!((cls == 0 && type == 31) || (cls == 1024 && (type == 1 || type == 2)))) {
        return false;
    }
    for (unsigned i = 0; i < 4; ++i) {
        if (!strsep(&line, ",")) {
            return false;
        }
    }
    event->vscp_class = cls;
    event->vscp_type = type;
    while (line) {
        unsigned value;
        if (event->sizeData == VSCP_MAX_DATA || !number(strsep(&line, ","), 255, &value)) {
            return false;
        }
        event->pdata[event->sizeData++] = value;
    }
    return true;
}

static bool poll_requests(link_t *link, protocol_t *protocol)
{
    unsigned waiting;
    if (!send_text(link, "CDTA\r\n") || !receive_line(link) ||
        !number(link->line, UINT32_MAX, &waiting) ||
        !receive_line(link) || !is_ok(link->line)) {
        return false;
    }
    // Complete each RETR transaction before sending any register response.
    if (waiting > 8) {
        waiting = 8;
    }
    while (waiting--) {
        uint8_t data[VSCP_MAX_DATA];
        vscp_event_t event = {.pdata = data};
        if (!send_text(link, "RETR 1\r\n") || !receive_line(link)) {
            return false;
        }
        if (!strncmp(link->line, "-OK", 3)) {
            break;
        }
        const bool parsed = parse_event(link->line, &event);
        if (!receive_line(link) || !is_ok(link->line) ||
            (parsed && !protocol_receive(protocol, &event))) {
            return false;
        }
    }
    return true;
}

static bool publish_status(protocol_t *protocol, node_status_t current,
                           const node_status_t *previous, bool known)
{
    const bool changed_address = current.zone != previous->zone ||
                                 current.subzone != previous->subzone;
    const unsigned bits = DARK | BRIGHT;
    const unsigned changed = !known || changed_address
        ? bits : (current.status ^ previous->status) & bits;

    // Publish clears before assertions when the reading jumps between extremes.
    for (unsigned on = 0; on <= 1; ++on) {
        for (unsigned index = 0; index < 2; ++index) {
            const unsigned mask = 1U << index;
            if ((changed & mask) && !!(current.status & mask) == on) {
                if (!protocol_condition(protocol, on, index, current.zone, current.subzone)) {
                    return false;
                }
            }
        }
    }
    return true;
}

static bool publish(protocol_t *protocol, node_status_t *previous,
                    bool *known, int64_t *heartbeat)
{
    const int64_t now = esp_timer_get_time();
    if (now >= *heartbeat) {
        if (!protocol_announce(protocol)) {
            return false;
        }
        *heartbeat = now + INT64_C(30000000);
    }

    node_status_t current;
    for (unsigned i = 0; i < 8 && node_next_event(&current); ++i) {
        if (!publish_status(protocol, current, previous, *known)) {
            return false;
        }
        *previous = current;
        *known = true;
    }
    return true;
}

void link_task(void *arg)
{
    (void)arg;
    link_t *link = calloc(1, sizeof(*link));
    if (!link) {
        ESP_LOGE(TAG, "Cannot allocate link state");
        vTaskDelete(NULL);
        return;
    }
    for (unsigned i = 0; i < sizeof(node_guid); ++i) {
        snprintf(link->guid + 3 * i, sizeof(link->guid) - 3 * i,
                 i == 15 ? "%02X" : "%02X:", node_guid[i]);
    }
    for (;;) {
        xEventGroupWaitBits(network_flags, WIFI_READY, pdFALSE, pdTRUE, portMAX_DELAY);
        link->fd = dial();
        if (link->fd >= 0) {
            link->cursor = link->end = 0;
            protocol_t protocol;
            if (authenticate(link) &&
                protocol_connect(&protocol, send_wire_event, link, node_guid, CONFIG_LDR_MDF_URL,
                                 esp_app_get_description()->version, *CONFIG_LDR_OTA_URL != 0)) {
                ESP_LOGI(TAG, "VSCP link connected");
                node_begin_events();
                node_status_t previous = {0};
                bool known = false;
                int64_t heartbeat = esp_timer_get_time() + INT64_C(30000000);
                while ((xEventGroupGetBits(network_flags) & WIFI_READY) &&
                       publish(&protocol, &previous, &known, &heartbeat) &&
                       poll_requests(link, &protocol)) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                node_end_events();
            }
            close(link->fd);
        }
        ESP_LOGW(TAG, "VSCP link unavailable, reconnecting in 5 s");
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
