#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "node.h"

static const char *TAG = "ldr_ota";

void ota_confirm(bool healthy)
{
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        if (healthy) {
            ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
            ESP_LOGI(TAG, "OTA image confirmed after ADC self-test");
        } else {
            ESP_LOGE(TAG, "ADC self-test failed, requesting rollback");
            ESP_ERROR_CHECK(esp_ota_mark_app_invalid_rollback_and_reboot());
        }
    }
}

static int version_code(const char *version)
{
    unsigned a, b, c;
    char extra;
    if (sscanf(version, "%3u.%3u.%3u%c", &a, &b, &c, &extra) != 3 ||
        a > 255 || b > 255 || c > 255) {
        return -1;
    }
    return (a << 16) | (b << 8) | c;
}

static esp_err_t install_image(esp_http_client_handle_t client, int64_t length)
{
    enum { DESC_OFFSET = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t),
           HEADER_SIZE = DESC_OFFSET + sizeof(esp_app_desc_t) };
    const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
    if (!slot || length < HEADER_SIZE || length > slot->size) {
        return ESP_ERR_INVALID_SIZE;
    }
    char buffer[1024];
    if (esp_http_client_read_response(client, buffer, HEADER_SIZE) != HEADER_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_app_desc_t incoming;
    memcpy(&incoming, buffer + DESC_OFFSET, sizeof(incoming));
    const esp_app_desc_t *running = esp_app_get_description();
    const int current = version_code(running->version);
    if (incoming.magic_word != ESP_APP_DESC_MAGIC_WORD ||
        memcmp(incoming.project_name, running->project_name, sizeof(incoming.project_name)) ||
        !memchr(incoming.version, '\0', sizeof(incoming.version)) ||
        current < 0 || version_code(incoming.version) <= current) {
        return ESP_ERR_INVALID_VERSION;
    }

    esp_ota_handle_t handle;
    esp_err_t err = esp_ota_begin(slot, length, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_ota_write(handle, buffer, HEADER_SIZE);
    int64_t remaining = length - HEADER_SIZE;
    while (err == ESP_OK && remaining > 0) {
        const int request = remaining < (int64_t)sizeof(buffer) ? (int)remaining : (int)sizeof(buffer);
        const int count = esp_http_client_read(client, buffer, request);
        if (count <= 0) {
            err = ESP_FAIL;
            break;
        }
        err = esp_ota_write(handle, buffer, count);
        remaining -= count;
    }
    if (err != ESP_OK || !esp_http_client_is_complete_data_received(client)) {
        esp_ota_abort(handle);
        return err == ESP_OK ? ESP_FAIL : err;
    }
    err = esp_ota_end(handle);
    return err == ESP_OK ? esp_ota_set_boot_partition(slot) : err;
}

static esp_err_t update(void)
{
    if (strncmp(CONFIG_LDR_OTA_URL, "https://", 8) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_http_client_config_t http = {
        .url = CONFIG_LDR_OTA_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true,
        .timeout_ms = 15000
    };
    esp_http_client_handle_t client = esp_http_client_init(&http);
    if (!client) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = esp_http_client_open(client, 0);
    if (err == ESP_OK) {
        const int64_t length = esp_http_client_fetch_headers(client);
        err = esp_http_client_get_status_code(client) == 200
            ? install_image(client, length) : ESP_FAIL;
        esp_http_client_close(client);
    }
    esp_http_client_cleanup(client);
    return err;
}

void ota_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "OTA requested at boot");
    if (xEventGroupWaitBits(network_flags, WIFI_READY, pdFALSE, pdTRUE,
                           pdMS_TO_TICKS(30000)) & WIFI_READY) {
        const esp_sntp_config_t time_config = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_LDR_OTA_NTP);
        esp_err_t err = esp_netif_sntp_init(&time_config);
        if (err == ESP_OK) {
            err = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(30000));
            esp_netif_sntp_deinit();
        }
        if (err == ESP_OK) {
            err = update();
        }
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Update installed, rebooting");
            esp_restart();
        }
        ESP_LOGE(TAG, "Update failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGE(TAG, "Update aborted: Wi-Fi timeout");
    }
    vTaskDelete(NULL);
}
