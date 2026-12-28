#include "xz_music_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "token.h"

static const char *TAG = "xz_music/api";

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    FILE *file;
} response_ctx_t;

static void response_append(response_ctx_t *ctx, const char *data, size_t len)
{
    if (ctx->file) {
        fwrite(data, 1, len, ctx->file);
        return;
    }
    if (ctx->len + len + 1 > ctx->cap) {
        size_t cap = ctx->cap ? ctx->cap * 2 : 4096;
        while (cap < ctx->len + len + 1) cap *= 2;
        char *next = realloc(ctx->data, cap);
        if (!next) return;
        ctx->data = next;
        ctx->cap = cap;
    }
    memcpy(ctx->data + ctx->len, data, len);
    ctx->len += len;
    ctx->data[ctx->len] = '\0';
}

static esp_err_t http_event(esp_http_client_event_t *event)
{
    response_ctx_t *ctx = (response_ctx_t *)event->user_data;
    if (event->event_id == HTTP_EVENT_ON_DATA && ctx && event->data_len > 0) {
        response_append(ctx, (const char *)event->data, event->data_len);
    }
    return ESP_OK;
}

static void build_url(char *out, size_t out_len, const char *path)
{
    const char *base = CONFIG_XZ_MUSIC_SERVER_URL;
    size_t base_len = strlen(base);
    if (base_len > 0 && base[base_len - 1] == '/') base_len--;
    snprintf(out, out_len, "%.*s%s", (int)base_len, base, path);
}

static void set_headers(esp_http_client_handle_t client)
{
    const char *token = xz_music_token();
    if (token[0] != '\0') {
        char auth[160];
        snprintf(auth, sizeof(auth), "Bearer %s", token);
        esp_http_client_set_header(client, "Authorization", auth);
    }
    esp_http_client_set_header(client, "X-Device-Id", CONFIG_XZ_MUSIC_DEVICE_ID);
}

esp_err_t xz_music_api_voice(const uint8_t *wav, size_t wav_len, cJSON **response)
{
    if (!response) return ESP_ERR_INVALID_ARG;
    *response = NULL;

    char url[512];
    build_url(url, sizeof(url), "/api/device/voice");
    response_ctx_t ctx = {0};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 20000,
        .event_handler = http_event,
        .user_data = &ctx,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return ESP_ERR_NO_MEM;
    set_headers(client);
    esp_http_client_set_header(client, "Content-Type", "audio/wav");
    esp_http_client_set_post_field(client, (const char *)wav, (int)wav_len);

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "voice request failed: %s", esp_err_to_name(err));
        free(ctx.data);
        return err;
    }
    if (status != 200 || !ctx.data) {
        ESP_LOGE(TAG, "voice HTTP %d: %s", status, ctx.data ? ctx.data : "");
        free(ctx.data);
        return ESP_FAIL;
    }
    cJSON *json = cJSON_Parse(ctx.data);
    free(ctx.data);
    if (!json) return ESP_ERR_INVALID_RESPONSE;
    *response = json;
    return ESP_OK;
}

esp_err_t xz_music_api_download(const char *path, const char *dest_path)
{
    char url[512];
    build_url(url, sizeof(url), path);
    FILE *file = fopen(dest_path, "wb");
    if (!file) {
        ESP_LOGE(TAG, "cannot open %s", dest_path);
        return ESP_FAIL;
    }
    response_ctx_t ctx = {.file = file};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 20000,
        .event_handler = http_event,
        .user_data = &ctx,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        fclose(file);
        return ESP_ERR_NO_MEM;
    }
    set_headers(client);
    esp_err_t err = esp_http_client_open(client, 0);
    if (err == ESP_OK) {
        esp_http_client_fetch_headers(client);
        uint8_t buf[4096];
        while (true) {
            int got = esp_http_client_read(client, (char *)buf, sizeof(buf));
            if (got <= 0) break;
            fwrite(buf, 1, got, file);
        }
        int status = esp_http_client_get_status_code(client);
        if (status != 200) err = ESP_FAIL;
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    fclose(file);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "download failed: %s", url);
        remove(dest_path);
    }
    return err;
}

esp_err_t xz_music_api_get_memory(const char *path, uint8_t **data, size_t *len)
{
    if (!data || !len) return ESP_ERR_INVALID_ARG;
    *data = NULL;
    *len = 0;
    char url[512];
    build_url(url, sizeof(url), path);
    response_ctx_t ctx = {0};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 20000,
        .event_handler = http_event,
        .user_data = &ctx,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return ESP_ERR_NO_MEM;
    set_headers(client);
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || status != 200 || !ctx.data) {
        ESP_LOGE(TAG, "GET %s failed: %s HTTP %d", url, esp_err_to_name(err), status);
        free(ctx.data);
        return ESP_FAIL;
    }
    *data = (uint8_t *)ctx.data;
    *len = ctx.len;
    return ESP_OK;
}

esp_err_t xz_music_api_player(const char *action, int value, cJSON **response)
{
    if (response) *response = NULL;
    char url[512];
    build_url(url, sizeof(url), "/api/device/player");
    char body[128];
    if (value >= 0) {
        snprintf(body, sizeof(body), "{\"action\":\"%s\",\"value\":%d}", action, value);
    } else {
        snprintf(body, sizeof(body), "{\"action\":\"%s\"}", action);
    }
    response_ctx_t ctx = {0};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 10000,
        .event_handler = http_event,
        .user_data = &ctx,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return ESP_ERR_NO_MEM;
    set_headers(client);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, strlen(body));
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || status != 200) {
        ESP_LOGE(TAG, "player %s failed: %s HTTP %d", action, esp_err_to_name(err), status);
        free(ctx.data);
        return ESP_FAIL;
    }
    if (response && ctx.data) {
        *response = cJSON_Parse(ctx.data);
    }
    free(ctx.data);
    return ESP_OK;
}

esp_err_t xz_music_api_progress(int position_ms, int duration_ms)
{
    char url[512];
    build_url(url, sizeof(url), "/api/device/player/progress");
    char body[128];
    snprintf(body, sizeof(body),
             "{\"position_ms\":%d,\"duration_ms\":%d}",
             position_ms, duration_ms);
    response_ctx_t ctx = {0};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 8000,
        .event_handler = http_event,
        .user_data = &ctx,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return ESP_ERR_NO_MEM;
    set_headers(client);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, strlen(body));
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    free(ctx.data);
    if (err != ESP_OK || status != 200) {
        ESP_LOGD(TAG, "progress HTTP %d: %s", status, esp_err_to_name(err));
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t xz_music_api_state(cJSON **response)
{
    if (!response) return ESP_ERR_INVALID_ARG;
    *response = NULL;
    char url[512];
    build_url(url, sizeof(url), "/api/device/state");
    response_ctx_t ctx = {0};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 10000,
        .event_handler = http_event,
        .user_data = &ctx,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return ESP_ERR_NO_MEM;
    set_headers(client);
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || status != 200 || !ctx.data) {
        ESP_LOGD(TAG, "state GET failed: %s HTTP %d", esp_err_to_name(err), status);
        free(ctx.data);
        return ESP_FAIL;
    }
    cJSON *json = cJSON_Parse(ctx.data);
    free(ctx.data);
    if (!json) return ESP_ERR_INVALID_RESPONSE;
    *response = json;
    return ESP_OK;
}

void xz_music_api_free_response(cJSON *response)
{
    if (response) cJSON_Delete(response);
}
