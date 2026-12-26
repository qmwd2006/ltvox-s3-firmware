#include "ota.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "ltvox/ota";
static volatile bool s_ota_active;

static void build_url(char *out, size_t out_len, const char *path)
{
    if (strncmp(path, "http://", 7) == 0 || strncmp(path, "https://", 8) == 0) {
        strlcpy(out, path, out_len);
        return;
    }
    const char *base = CONFIG_LTVOX_SERVER_URL;
    size_t base_len = strlen(base);
    if (base_len > 0 && base[base_len - 1] == '/') base_len--;
    snprintf(out, out_len, "%.*s%s", (int)base_len, base, path);
}

const char *ltvox_ota_version(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    return desc ? desc->version : "unknown";
}

static void ota_task(void *arg)
{
    char *path = (char *)arg;
    char url[512];
    build_url(url, sizeof(url), path ? path : "/api/device/firmware");

    const esp_partition_t *update = esp_ota_get_next_update_partition(NULL);
    if (!update) {
        ESP_LOGE(TAG, "no OTA update partition");
        goto done;
    }

    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 60000,
        .buffer_size = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        ESP_LOGE(TAG, "HTTP client allocation failed");
        goto done;
    }

    char version[32];
    strlcpy(version, ltvox_ota_version(), sizeof(version));
    esp_http_client_set_header(client, "X-Device-Id", CONFIG_LTVOX_DEVICE_ID);
    esp_http_client_set_header(client, "X-Current-Version", version);
    if (CONFIG_LTVOX_DEVICE_TOKEN[0] != '\0') {
        char auth[160];
        snprintf(auth, sizeof(auth), "Bearer %s", CONFIG_LTVOX_DEVICE_TOKEN);
        esp_http_client_set_header(client, "Authorization", auth);
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP open failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        goto done;
    }
    int content_len = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status == 204 || status == 304) {
        ESP_LOGI(TAG, "no firmware update (HTTP %d, current %s)", status, version);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        goto done;
    }
    if (status != 200) {
        ESP_LOGE(TAG, "firmware GET HTTP %d", status);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        goto done;
    }

    esp_ota_handle_t ota = 0;
    err = esp_ota_begin(update, OTA_SIZE_UNKNOWN, &ota);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin: %s", esp_err_to_name(err));
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        goto done;
    }

    uint8_t buf[4096];
    uint32_t written = 0;
    while (true) {
        int got = esp_http_client_read(client, (char *)buf, sizeof(buf));
        if (got == 0) break;
        if (got < 0) {
            ESP_LOGE(TAG, "firmware read failed");
            esp_ota_abort(ota);
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            goto done;
        }
        err = esp_ota_write(ota, buf, (size_t)got);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write: %s", esp_err_to_name(err));
            esp_ota_abort(ota);
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            goto done;
        }
        written += (uint32_t)got;
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (content_len > 0 && written != (uint32_t)content_len) {
        ESP_LOGE(TAG, "short OTA image: %u/%d", written, content_len);
        esp_ota_abort(ota);
        goto done;
    }
    err = esp_ota_end(ota);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end: %s", esp_err_to_name(err));
        goto done;
    }
    err = esp_ota_set_boot_partition(update);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition: %s", esp_err_to_name(err));
        goto done;
    }

    ESP_LOGI(TAG, "OTA complete: %u bytes, version %s -> reboot", written, version);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();

done:
    s_ota_active = false;
    free(path);
    vTaskDelete(NULL);
}

esp_err_t ltvox_ota_start(const char *path)
{
    if (s_ota_active) return ESP_ERR_INVALID_STATE;
    s_ota_active = true;
    char *copy = strdup(path && path[0] ? path : "/api/device/firmware");
    if (!copy) {
        s_ota_active = false;
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(ota_task, "ota", 8192, copy, 5, NULL) != pdPASS) {
        free(copy);
        s_ota_active = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
