#include "token.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "xz_music/token";
static char s_token[160];

static bool is_hex(uint8_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static bool valid_token(const char *token)
{
    size_t len = strlen(token);
    if (len < 16 || len >= sizeof(s_token)) return false;
    for (size_t i = 0; i < len; i++) {
        if (!is_hex((uint8_t)token[i])) return false;
    }
    return true;
}

void xz_music_token_load(void)
{
    s_token[0] = '\0';
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) return;

    nvs_handle_t handle = 0;
    if (nvs_open("xz_music", NVS_READWRITE, &handle) != ESP_OK) return;
    size_t size = 0;
    if (nvs_get_str(handle, "device_token", NULL, &size) == ESP_OK &&
        size > 0 && size < sizeof(s_token)) {
        char *buf = malloc(size + 1);
        if (buf) {
            memcpy(buf, "", 0);
            size_t n = size;
            if (nvs_get_str(handle, "device_token", buf, &n) == ESP_OK) {
                buf[size] = '\0';
                if (valid_token(buf)) strlcpy(s_token, buf, sizeof(s_token));
            }
            free(buf);
        }
    }
    nvs_close(handle);
}

esp_err_t xz_music_token_save(const char *token)
{
    if (!token || !valid_token(token)) return ESP_ERR_INVALID_ARG;

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) return err;

    nvs_handle_t handle = 0;
    err = nvs_open("xz_music", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_str(handle, "device_token", token);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err == ESP_OK) {
        strlcpy(s_token, token, sizeof(s_token));
        ESP_LOGI(TAG, "device token saved to NVS");
    }
    return err;
}

const char *xz_music_token(void)
{
    if (s_token[0] != '\0') return s_token;
    return CONFIG_XZ_MUSIC_DEVICE_TOKEN;
}

esp_err_t xz_music_token_endpoint(uint32_t session_id, const uint8_t *inbuf, ssize_t inlen, uint8_t **outbuf, ssize_t *outlen, void *priv_data)
{
    (void)session_id;
    (void)priv_data;
    char token[sizeof(s_token)];
    size_t best_start = 0, best_len = 0, cur_start = 0, cur_len = 0;
    if (inbuf && inlen > 0) {
        for (size_t i = 0; i < inlen; i++) {
            if (is_hex(inbuf[i])) {
                if (cur_len == 0) cur_start = i;
                cur_len++;
                if (cur_len > best_len) {
                    best_len = cur_len;
                    best_start = cur_start;
                }
            } else {
                cur_len = 0;
            }
        }
    }
    if (best_len < 16 || best_len >= sizeof(token)) {
        ESP_LOGE(TAG, "token endpoint: no valid hex token");
        *outbuf = (uint8_t *)strdup("FAIL");
        *outlen = strlen("FAIL") + 1;
        return ESP_FAIL;
    }
    memcpy(token, inbuf + best_start, best_len);
    token[best_len] = '\0';
    if (xz_music_token_save(token) != ESP_OK) {
        *outbuf = (uint8_t *)strdup("FAIL");
        *outlen = strlen("FAIL") + 1;
        return ESP_FAIL;
    }
    *outbuf = (uint8_t *)strdup("SUCCESS");
    *outlen = strlen("SUCCESS") + 1;
    return ESP_OK;
}
