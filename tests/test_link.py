"""Exercise the actual firmware TCP transport on a host with a mock daemon."""

import os
from pathlib import Path
import socket
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
GUID = bytes.fromhex("ff ff ff ff ff ff ff fe 24 6f 28 01 02 03 00 00")
MDF_URL = b"https://example.org/ldr-node.xml"
GUID_TEXT = ":".join(f"{byte:02X}" for byte in GUID)

SHIMS = {
    "esp_app_desc.h": """
static inline const struct { const char *version; } *esp_app_get_description(void)
{
    static const typeof(*esp_app_get_description()) description = {"1.1.0"};
    return &description;
}
""",
    "esp_log.h": """
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
""",
    "esp_timer.h": """
#include <stdint.h>
#include <time.h>
static inline int64_t esp_timer_get_time(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * INT64_C(1000000) + now.tv_nsec / 1000;
}
""",
    "freertos/FreeRTOS.h": """
#define BIT0 1
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY 0
#define pdMS_TO_TICKS(ms) (ms)
""",
    "freertos/event_groups.h": """
typedef void *EventGroupHandle_t;
#define xEventGroupWaitBits(group, flags, clear, all, timeout) ((void)(flags))
#define xEventGroupGetBits(group) BIT0
""",
    "freertos/task.h": """
#include <unistd.h>
#define vTaskDelay(ms) usleep((ms) * 1000)
#define vTaskDelete(task) ((void)(task))
""",
    "lwip/netdb.h": "#include <netdb.h>\n",
    "lwip/sockets.h": "#include <sys/socket.h>\n",
}

NODE_FIXTURE = """
#include <assert.h>
#include <string.h>
#include "light.h"
#include "node.h"

EventGroupHandle_t network_flags;
uint8_t node_guid[16] = {255,255,255,255,255,255,255,254,36,111,40,1,2,3,0,0};
static unsigned next;

void node_begin_events(void) { next = 0; }
void node_end_events(void) {}

bool node_next_event(node_status_t *snapshot)
{
    const node_status_t states[] = {
        { SAMPLE_VALID, 12, 2 }, { SAMPLE_VALID | BRIGHT, 12, 2 },
        { SAMPLE_VALID | DARK, 12, 2 }
    };
    if (next >= sizeof(states) / sizeof(*states)) {
        return false;
    }
    *snapshot = states[next++];
    return true;
}

static uint8_t config[6] = {25, 75, 5, 3, 0, 0};
static uint8_t user_id[5];

void node_read(uint32_t address, uint8_t *out, size_t count)
{
    assert(address == 0 && count == REG_STATUS + 1);
    memset(out, 0, count);
    memcpy(out, config, sizeof(config));
}

void node_write_config(uint32_t address, const uint8_t *in, size_t count)
{
    assert(address == 0 && count == 3);
    uint8_t candidate[sizeof(config)];
    memcpy(candidate, config, sizeof(candidate));
    memcpy(candidate + address, in, count);
    if (light_config_valid(candidate)) {
        memcpy(config, candidate, sizeof(config));
    }
}

void node_get_user_id(uint8_t out[5]) { memcpy(out, user_id, 5); }
void node_set_user_id(const uint8_t in[5]) { memcpy(user_id, in, 5); }
static uint8_t error_count;
void node_get_diagnostics(uint8_t *alarm, uint8_t *errors, bool clear_alarm)
{
    (void)clear_alarm;
    if (alarm) *alarm = 0;
    if (errors) *errors = error_count;
}
void node_set_error_count(uint8_t value) { error_count = value; }
void node_restore_defaults(void)
{
    memcpy(config, light_defaults, sizeof(config));
    memset(user_id, 0, sizeof(user_id));
}

int main(void)
{
    link_task(NULL);
}
"""


def request(event_class, event_type, payload):
    fields = [96, event_class, event_type, 0, "", 0, GUID_TEXT, *payload]
    return ",".join(map(str, fields)).encode() + b"\r\n"


def run_daemon(server):
    read_payload = GUID + bytes.fromhex("ff ff ff d0 00 10")
    requests = [
        request(1024, 1, bytes(16) + read_payload[16:]),
        request(1024, 1, GUID + bytes.fromhex("ff ff ff ff 00 02")),
        request(1024, 1, read_payload),
        request(1024, 2, GUID + bytes.fromhex("00 00 00 00 50 60 05")),
        request(1024, 2, GUID + bytes.fromhex("00 00 00 00 60 50 05")),
        request(1024, 2, GUID + bytes.fromhex("ff ff ff 84 11 22")),
        request(1024, 1, GUID + bytes.fromhex("ff ff ff 84 00 05")),
        request(1024, 2, GUID + bytes.fromhex("ff ff ff a2 aa")),
        request(1024, 1, GUID + bytes.fromhex("00 00 00 00 00 03")),
        request(1024, 2, GUID + bytes.fromhex("ff ff ff a2 55")),
        request(1024, 2, GUID + bytes.fromhex("ff ff ff a2 aa")),
        request(1024, 1, GUID + bytes.fromhex("00 00 00 00 00 03")),
        request(1024, 2, GUID + bytes.fromhex("ff ff ff 83 23")),
        request(1024, 1, GUID + bytes.fromhex("ff ff ff 83 00 01")),
        request(1024, 44, bytes.fromhex("00 00 00 00 10")),
        request(1024, 1, GUID + bytes.fromhex("ff ff ff 94 00 03")),
        request(1024, 1, GUID + bytes.fromhex("ff ff ff e0 00 20")),
        request(0, 31, b""),
    ]
    expected = [
        (1026, 2, b"ESP32 LDR"),
        (20, 4, bytes([0, 12, 2])),
        (20, 4, bytes([1, 12, 2])),
        (20, 3, bytes([1, 12, 2])),
        (20, 4, bytes([1, 12, 2])),
        (20, 3, bytes([0, 12, 2])),
        (1024, 3, bytes.fromhex("ff ff ff d0") + GUID),
        (1024, 3, bytes.fromhex("00 00 00 00 50 60 05")),
        (1024, 3, bytes.fromhex("00 00 00 00 50 60 05")),
        (1024, 3, bytes.fromhex("ff ff ff 84 11 22")),
        (1024, 3, bytes.fromhex("ff ff ff 84 11 22 00 00 00")),
        (1024, 3, bytes.fromhex("ff ff ff a2 00")),
        (1024, 3, bytes.fromhex("00 00 00 00 50 60 05")),
        (1024, 3, bytes.fromhex("ff ff ff a2 00")),
        (1024, 3, bytes.fromhex("ff ff ff a2 00")),
        (1024, 3, bytes.fromhex("00 00 00 00 19 4b 05")),
        (1024, 3, bytes.fromhex("ff ff ff 83 23")),
        (1024, 3, bytes.fromhex("ff ff ff 83 23")),
        (1024, 3, bytes.fromhex("ff ff ff 94 01 01 00")),
        (1024, 3, bytes.fromhex("ff ff ff e0") + MDF_URL),
        (1024, 32, GUID + MDF_URL),
    ]
    conn, _ = server.accept()
    with conn, conn.makefile("rb") as stream:
        conn.settimeout(4)
        conn.sendall(b"+O")
        conn.sendall(b"K - daemon\r\n")
        for login in (b"USER test\r\n", b"PASS test\r\n"):
            assert stream.readline() == login
            conn.sendall(b"+OK\r\n")
        seen = []
        while len(seen) < len(expected):
            command = stream.readline()
            if command == b"CDTA\r\n":
                conn.sendall(f"{len(requests)}\r\n+OK\r\n".encode())
            elif command == b"RETR 1\r\n":
                conn.sendall(requests.pop(0) + b"+OK\r\n")
            else:
                assert command.startswith(b"SEND "), command
                fields = command[5:].decode().strip().split(",")
                assert fields[6] == GUID_TEXT
                cls, typ = map(int, fields[1:3])
                seen.append((cls, typ, bytes(map(int, fields[7:]))))
                conn.sendall(b"+OK\r\n")
        assert seen == expected, seen


def main():
    with tempfile.TemporaryDirectory() as folder, socket.socket() as server:
        server.bind(("127.0.0.1", 0))
        server.listen(1)
        server.settimeout(5)
        port = server.getsockname()[1]
        temp = Path(folder)
        for name, content in SHIMS.items():
            dest = temp / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_text(content)
        fixture = temp / "fixture.c"
        fixture.write_text(NODE_FIXTURE)
        executable = temp / "link-test"
        subprocess.run(
            [os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
             "-I", folder, "-I", str(ROOT / "main"), "-I", str(ROOT / "main/upstream"), '-DCONFIG_LDR_VSCP_HOST="127.0.0.1"',
             f"-DCONFIG_LDR_VSCP_PORT={port}", '-DCONFIG_LDR_VSCP_USER="test"',
             '-DCONFIG_LDR_VSCP_PASSWORD="test"', f'-DCONFIG_LDR_MDF_URL="{MDF_URL.decode()}"',
             '-DCONFIG_LDR_OTA_URL=""', str(ROOT / "main/link.c"),
             str(ROOT / "main/protocol.c"), str(ROOT / "main/light.c"),
             str(ROOT / "main/upstream/vscp-firmware-level2.c"),
             str(ROOT / "main/upstream/vscp-firmware-helper.c"),
             str(fixture), "-lm", "-o", str(executable)], check=True,
        )
        with subprocess.Popen([executable]) as firmware:
            try:
                run_daemon(server)
            finally:
                firmware.terminate()
    print("Mock-daemon TCP tests passed for login, events, discovery and registers")


if __name__ == "__main__":
    main()
