#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "light.h"
#include "node.h"

#define OTA_BUTTON GPIO_NUM_27

_Static_assert(sizeof(CONFIG_LDR_MDF_URL) <= 33, "MDF URL must fit 32 bytes");
_Static_assert(sizeof(CONFIG_LDR_WIFI_SSID) <= 33, "SSID must fit 32 bytes");
_Static_assert(sizeof(CONFIG_LDR_WIFI_PASSWORD) <= 64, "Passphrase must fit 63 bytes");

static const char *TAG = "ldr";
EventGroupHandle_t network_flags;
uint8_t node_guid[16] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfe};
static SemaphoreHandle_t lock;
static QueueHandle_t events;
static bool link_active;
static nvs_handle_t nvs;
static adc_oneshot_unit_handle_t adc;
static uint8_t settings[REG_CONFIG_COUNT + 5];
static light_state_t light;
static uint16_t raw;
static uint8_t percent;
static bool valid;
static uint8_t alarm;
static uint8_t errors;
static unsigned consecutive_good;

static uint8_t read_byte(uint32_t addr)
{
    if (addr < REG_CONFIG_COUNT) {
        return settings[addr];
    }
    switch (addr) {
    case REG_PERCENT: return percent;
    case REG_RAW_MSB: return raw >> 8;
    case REG_RAW_LSB: return raw & 255;
    case REG_STATUS: return light.active | (valid ? SAMPLE_VALID : 0);
    default: return 0;
    }
}

static void record_error(void)
{
    if (errors < 255) {
        ++errors;
    }
}

static void queue_state(void)
{
    if (!link_active || !valid) {
        return;
    }
    const node_status_t snapshot = {read_byte(REG_STATUS),
                                    settings[REG_ZONE], settings[REG_SUBZONE]};
    if (xQueueSend(events, &snapshot, 0) != pdTRUE) {
        xQueueReset(events);
        xQueueSend(events, &snapshot, 0);
        record_error();
    }
}

static void save_settings(const uint8_t *candidate)
{
    if (memcmp(settings, candidate, sizeof(settings)) == 0) {
        return;
    }
    esp_err_t err = nvs_set_blob(nvs, "settings_v1", candidate, sizeof(settings));
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    if (err == ESP_OK) {
        if (memcmp(settings, candidate, REG_DEBOUNCE + 1) != 0) {
            memset(light.streak, 0, sizeof(light.streak));
        }
        const bool changed_address = settings[REG_ZONE] != candidate[REG_ZONE] ||
                                     settings[REG_SUBZONE] != candidate[REG_SUBZONE];
        memcpy(settings, candidate, sizeof(settings));
        if (changed_address) {
            queue_state();
        }
    } else {
        record_error();
        ESP_LOGE(TAG, "Settings persistence failed: %s", esp_err_to_name(err));
    }
}

void node_begin_events(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    xQueueReset(events);
    link_active = true;
    queue_state();
    xSemaphoreGive(lock);
}

void node_end_events(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    link_active = false;
    xSemaphoreGive(lock);
}

bool node_next_event(node_status_t *snapshot)
{
    return xQueueReceive(events, snapshot, 0) == pdTRUE;
}

void node_read(uint32_t addr, uint8_t *out, size_t count)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    for (size_t i = 0; i < count; ++i) {
        out[i] = read_byte(addr + i);
    }
    xSemaphoreGive(lock);
}

void node_write_config(uint32_t addr, const uint8_t *in, size_t count)
{
    uint8_t candidate[sizeof(settings)];
    xSemaphoreTake(lock, portMAX_DELAY);
    memcpy(candidate, settings, sizeof(candidate));
    memcpy(candidate + addr, in, count);
    if (light_config_valid(candidate)) {
        save_settings(candidate);
    }
    xSemaphoreGive(lock);
}

void node_get_user_id(uint8_t out[5])
{
    xSemaphoreTake(lock, portMAX_DELAY);
    memcpy(out, settings + REG_CONFIG_COUNT, 5);
    xSemaphoreGive(lock);
}

void node_set_user_id(const uint8_t in[5])
{
    uint8_t candidate[sizeof(settings)];
    xSemaphoreTake(lock, portMAX_DELAY);
    memcpy(candidate, settings, sizeof(candidate));
    memcpy(candidate + REG_CONFIG_COUNT, in, 5);
    save_settings(candidate);
    xSemaphoreGive(lock);
}

void node_restore_defaults(void)
{
    uint8_t candidate[sizeof(settings)] = {0};
    memcpy(candidate, light_defaults, REG_CONFIG_COUNT);
    xSemaphoreTake(lock, portMAX_DELAY);
    save_settings(candidate);
    xSemaphoreGive(lock);
}

void node_get_diagnostics(uint8_t *alarm_status, uint8_t *error_count, bool clear_alarm)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (alarm_status) {
        *alarm_status = alarm;
        if (clear_alarm) {
            alarm = 0;
        }
    }
    if (error_count) {
        *error_count = errors;
    }
    xSemaphoreGive(lock);
}

void node_set_error_count(uint8_t value)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    errors = value;
    xSemaphoreGive(lock);
}

static bool sample(void)
{
    unsigned sum = 0;
    bool ok = true;
    for (unsigned i = 0; i < 8; ++i) {
        int value;
        if (adc_oneshot_read(adc, ADC_CHANNEL_6, &value) != ESP_OK) {
            ok = false;
            break;
        }
        sum += value;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    const bool recovered = ok && !valid;
    valid = ok;
    if (ok) {
        const uint8_t prior = light.active;
        raw = (sum + 4) / 8;
        percent = (raw * 100U + 2047U) / 4095U;
        light_step(&light, settings, percent);
        if (recovered || light.active != prior) {
            queue_state();
        }
        if (consecutive_good < 255) {
            ++consecutive_good;
        }
    } else {
        record_error();
        alarm |= 1;
        consecutive_good = 0;
        memset(light.streak, 0, sizeof(light.streak));
    }
    xSemaphoreGive(lock);
    return ok;
}

static void sampling_task(void *arg)
{
    (void)arg;
    for (;;) {
        sample();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(network_flags, WIFI_READY);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(network_flags, WIFI_READY);
    }
}

static void wifi_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!(xEventGroupGetBits(network_flags) & WIFI_READY)) {
            esp_wifi_connect();
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

static void start_wifi(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    if (!esp_netif_create_default_wifi_sta()) {
        ESP_ERROR_CHECK(ESP_FAIL);
    }
    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));

    wifi_config_t config = {.sta = {
        .ssid = CONFIG_LDR_WIFI_SSID,
        .password = CONFIG_LDR_WIFI_PASSWORD,
        .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        .pmf_cfg = {.capable = true}
    }};
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

static void confirm_initial_health(void)
{
    const unsigned samples = settings[REG_DEBOUNCE] < 3 ? 3 : settings[REG_DEBOUNCE];
    for (unsigned attempt = 0; attempt < samples + 7 && consecutive_good < samples; ++attempt) {
        sample();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    ota_confirm(consecutive_good >= 3);
}

void app_main(void)
{
    const gpio_config_t button = {.pin_bit_mask = 1ULL << OTA_BUTTON,
        .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    ESP_ERROR_CHECK(gpio_config(&button));
    const bool update_requested = !gpio_get_level(OTA_BUTTON);

    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_open("ldr", NVS_READWRITE, &nvs));
    size_t size = sizeof(settings);
    if (nvs_get_blob(nvs, "settings_v1", settings, &size) != ESP_OK ||
        size != sizeof(settings) || !light_config_valid(settings)) {
        memset(settings, 0, sizeof(settings));
        memcpy(settings, light_defaults, REG_CONFIG_COUNT);
    }
    lock = xSemaphoreCreateMutex();
    network_flags = xEventGroupCreate();
    events = xQueueCreate(32, sizeof(node_status_t));
    ESP_ERROR_CHECK(lock && network_flags && events ? ESP_OK : ESP_ERR_NO_MEM);

    ESP_ERROR_CHECK(esp_read_mac(node_guid + 8, ESP_MAC_WIFI_STA));
    char guid_text[48];
    for (unsigned i = 0; i < sizeof(node_guid); ++i) {
        snprintf(guid_text + 3 * i, sizeof(guid_text) - 3 * i,
                 i == 15 ? "%02X" : "%02X:", node_guid[i]);
    }
    ESP_LOGI(TAG, "VSCP GUID %s", guid_text);

    const adc_oneshot_unit_init_cfg_t unit = {.unit_id = ADC_UNIT_1};
    const adc_oneshot_chan_cfg_t channel = {.atten = ADC_ATTEN_DB_12,
                                            .bitwidth = ADC_BITWIDTH_12};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit, &adc));
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc, ADC_CHANNEL_6, &channel));
    if (*CONFIG_LDR_WIFI_SSID) {
        start_wifi();
    }
    confirm_initial_health();

    ESP_ERROR_CHECK(xTaskCreate(sampling_task, "ldr_adc", 3072, NULL, 5, NULL)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    if (!*CONFIG_LDR_WIFI_SSID) {
        ESP_LOGW(TAG, "Set Wi-Fi credentials in menuconfig to enable networking");
        return;
    }
    ESP_ERROR_CHECK(xTaskCreate(wifi_task, "ldr_wifi", 3072, NULL, 4, NULL)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    if (*CONFIG_LDR_VSCP_HOST) {
        ESP_ERROR_CHECK(xTaskCreate(link_task, "vscp_link", 6144, NULL, 4, NULL)
                        == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    }
    if (update_requested && *CONFIG_LDR_OTA_URL) {
        ESP_ERROR_CHECK(xTaskCreate(ota_task, "ldr_ota", 8192, NULL, 4, NULL)
                        == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    }
}
