#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "audio_io.h"
#include "audio_driver.h"
#include "bsp_board.h"
#include "button_driver.h"
#include "xz_music_api.h"
#include "ota.h"
#include "token.h"
#include "mic_speech.h"
#include "rgb_led_driver.h"
#include "tca9555_driver.h"
#include "wifi.h"

static const char *TAG = "xz_music/app";

#define CAPTURE_SAMPLES (16000 * 8)
#define VOICE_QUEUE_LEN 2

typedef enum {
    VOICE_EVENT_SEND = 1,
} voice_event_t;

static int16_t *s_capture;
static size_t s_capture_len;
static volatile bool s_capture_active;
static volatile bool s_key2_down;
static volatile bool s_key3_down;
static volatile bool s_factory_reset_pending;
static volatile bool s_factory_reset_combo;
static QueueHandle_t s_voice_queue;
static uint8_t s_volume = PLAYER_VOLUME;
static bool s_resume_after_talk;

static void start_capture(void)
{
    if (s_capture_active) return;
    s_resume_after_talk = Audio_Get_Current_State() == ESP_ASP_STATE_RUNNING;
    if (s_resume_after_talk) Audio_Pause_Play();
    s_capture_len = 0;
    s_capture_active = true;
    Speech_StartCapture();
    set_rgb_mode(RGB_MODE_REC_COMMAND);
    ESP_LOGI(TAG, "capture start");
}

static void finish_capture(void)
{
    if (!s_capture_active) return;
    s_capture_active = false;
    Speech_StopCapture();
    set_rgb_mode(RGB_MODE_IDLE);
    voice_event_t event = VOICE_EVENT_SEND;
    xQueueSend(s_voice_queue, &event, pdMS_TO_TICKS(100));
    uint32_t peak = 0;
    uint64_t sum_abs = 0;
    const int16_t *samples = (const int16_t *)s_capture;
    for (size_t i = 0; i < s_capture_len; i++) {
        int32_t v = samples[i];
        if (v < 0) v = -v;
        if ((uint32_t)v > peak) peak = (uint32_t)v;
        sum_abs += (uint32_t)v;
    }
    uint32_t avg = s_capture_len ? (uint32_t)(sum_abs / s_capture_len) : 0;
    ESP_LOGI(TAG, "capture finish, samples=%u peak=%u avg=%u",
             (unsigned)s_capture_len, (unsigned)peak, (unsigned)avg);
}

static void capture_audio_cb(const int16_t *data, int samples, void *user_data)
{
    (void)user_data;
    if (!s_capture_active || !data || samples <= 0) return;
    size_t remain = CAPTURE_SAMPLES - s_capture_len;
    if ((size_t)samples > remain) samples = (int)remain;
    if (samples > 0) {
        memcpy(s_capture + s_capture_len, data, samples * sizeof(int16_t));
        s_capture_len += samples;
    }
}

static void write_u16(uint8_t *p, uint16_t v)
{
    p[0] = v & 0xff;
    p[1] = (v >> 8) & 0xff;
}

static void write_u32(uint8_t *p, uint32_t v)
{
    p[0] = v & 0xff;
    p[1] = (v >> 8) & 0xff;
    p[2] = (v >> 16) & 0xff;
    p[3] = (v >> 24) & 0xff;
}

static uint8_t *make_wav(const int16_t *samples, size_t count, size_t *out_len)
{
    size_t bytes = count * sizeof(int16_t);
    uint8_t *wav = malloc(44 + bytes);
    if (!wav) return NULL;
    memcpy(wav, "RIFF", 4);
    write_u32(wav + 4, 36 + bytes);
    memcpy(wav + 8, "WAVEfmt ", 8);
    write_u32(wav + 16, 16);
    write_u16(wav + 20, 1);
    write_u16(wav + 22, 1);
    write_u32(wav + 24, 16000);
    write_u32(wav + 28, 32000);
    write_u16(wav + 32, 2);
    write_u16(wav + 34, 16);
    memcpy(wav + 36, "data", 4);
    write_u32(wav + 40, bytes);
    memcpy(wav + 44, samples, bytes);
    *out_len = 44 + bytes;
    return wav;
}

static void play_reply(const char *path)
{
    if (!path || path[0] != '/') return;
    uint8_t *data = NULL;
    size_t len = 0;
    if (xz_music_api_get_memory(path, &data, &len) != ESP_OK) return;
    audio_play_wav(data, len);
    free(data);
}

static bool handle_command(cJSON *json)
{
    cJSON *command = cJSON_GetObjectItem(json, "player_command");
    if (!command) return false;
    cJSON *type = cJSON_GetObjectItem(command, "type");
    if (!type || !cJSON_IsString(type)) return false;

    const char *kind = type->valuestring;
    if (strcmp(kind, "play") == 0) {
        cJSON *url = cJSON_GetObjectItem(command, "url");
        if (!url || !cJSON_IsString(url)) return true;
        if (Audio_Play_Stream(url->valuestring) == ESP_OK) {
            set_rgb_mode(RGB_MODE_PLAYING);
        } else {
            ESP_LOGE(TAG, "MP3 stream failed");
        }
        return true;
    } else if (strcmp(kind, "pause") == 0) {
        Audio_Pause_Play();
        set_rgb_mode(RGB_MODE_IDLE);
        return true;
    } else if (strcmp(kind, "resume") == 0) {
        Audio_Resume_Play();
        set_rgb_mode(RGB_MODE_PLAYING);
        return true;
    } else if (strcmp(kind, "stop") == 0) {
        Audio_Stop_Play();
        set_rgb_mode(RGB_MODE_IDLE);
        return true;
    } else if (strcmp(kind, "volume") == 0) {
        cJSON *value = cJSON_GetObjectItem(command, "value");
        if (value && cJSON_IsNumber(value)) {
            s_volume = (uint8_t)value->valueint;
            Volume_Adjustment(s_volume);
        }
        return false;
    } else if (strcmp(kind, "mute") == 0) {
        Volume_Adjustment(0);
    } else if (strcmp(kind, "unmute") == 0) {
        Volume_Adjustment(s_volume);
        return false;
    } else if (strcmp(kind, "ota") == 0) {
        cJSON *url = cJSON_GetObjectItem(command, "url");
        const char *path = (url && cJSON_IsString(url)) ? url->valuestring : "/api/device/firmware";
        if (xz_music_ota_start(path) == ESP_OK) {
            ESP_LOGI(TAG, "OTA started from %s", path);
            set_rgb_mode(RGB_MODE_IDLE);
        }
        return false;
    } else if (strcmp(kind, "shutdown") == 0) {
        Audio_Stop_Play();
        audio_pa_enable(false);
        set_rgb_mode(RGB_MODE_IDLE);
        return true;
    }
    return false;
}

static void voice_worker(void *arg)
{
    (void)arg;
    voice_event_t event;
    while (xQueueReceive(s_voice_queue, &event, portMAX_DELAY) == pdTRUE) {
        if (event != VOICE_EVENT_SEND || s_capture_len == 0) continue;
        size_t wav_len = 0;
        uint8_t *wav = make_wav(s_capture, s_capture_len, &wav_len);
        if (!wav) continue;

        cJSON *json = NULL;
        ESP_LOGI(TAG, "uploading %u samples", (unsigned)s_capture_len);
        esp_err_t err = xz_music_api_voice(wav, wav_len, &json);
        free(wav);
        if (err == ESP_OK && json) {
            cJSON *reply = cJSON_GetObjectItem(json, "reply_url");
            if (reply && cJSON_IsString(reply) && reply->valuestring[0]) {
                play_reply(reply->valuestring);
            }
            bool command_controls = handle_command(json);
            if (!command_controls && s_resume_after_talk && Audio_Get_Current_State() != ESP_ASP_STATE_RUNNING) {
                Audio_Resume_Play();
                set_rgb_mode(RGB_MODE_PLAYING);
            }
            s_resume_after_talk = false;
            xz_music_api_free_response(json);
        } else {
            ESP_LOGE(TAG, "voice API failed: %s", esp_err_to_name(err));
        }
    }
}

static void boot_state_worker(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(3000));
    while (!xz_music_wifi_connected()) {
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    if (s_capture_active || audio_is_tts_playing()) {
        vTaskDelete(NULL);
        return;
    }

    cJSON *state = NULL;
    if (xz_music_api_state(&state) != ESP_OK || !state) {
        vTaskDelete(NULL);
        return;
    }

    cJSON *volume = cJSON_GetObjectItem(state, "volume");
    if (volume && cJSON_IsNumber(volume)) {
        s_volume = (uint8_t)volume->valueint;
        Volume_Adjustment(s_volume);
    }
    cJSON *current = cJSON_GetObjectItem(state, "current");
    cJSON *status = cJSON_GetObjectItem(state, "status");
    if (current && cJSON_IsString(current) && current->valuestring[0] &&
        status && cJSON_IsString(status) &&
        (strcmp(status->valuestring, "playing") == 0 || strcmp(status->valuestring, "paused") == 0)) {
        char media[512];
        snprintf(media, sizeof(media), "/api/device/media/%s", current->valuestring);
        if (Audio_Play_Stream(media) == ESP_OK) {
            if (strcmp(status->valuestring, "paused") == 0) {
                Audio_Pause_Play();
            } else {
                set_rgb_mode(RGB_MODE_PLAYING);
            }
        }
    }
    xz_music_api_free_response(state);
    vTaskDelete(NULL);
}

static void progress_worker(void *arg)
{
    (void)arg;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        if (!Audio_Is_MusicActive() || !xz_music_wifi_connected()) continue;
        uint32_t position = Audio_Get_PlayedMs();
        uint32_t duration = Audio_Get_DurationMs();
        if (duration == 0 && position == 0) continue;
        xz_music_api_progress((int)position, (int)duration);
    }
}

#if CONFIG_XZ_MUSIC_OTA_AUTO_CHECK
static void ota_check_worker(void *arg)
{
    (void)arg;
    const TickType_t interval = pdMS_TO_TICKS((uint32_t)CONFIG_XZ_MUSIC_OTA_CHECK_INTERVAL_MIN * 60U * 1000U);
    vTaskDelay(pdMS_TO_TICKS(15000));
    while (true) {
        if (!xz_music_wifi_connected()) {
            vTaskDelay(pdMS_TO_TICKS(30000));
            continue;
        }
        if (!s_capture_active && !audio_is_tts_playing() &&
            Audio_Get_Current_State() != ESP_ASP_STATE_RUNNING) {
            xz_music_ota_start("/api/device/firmware");
        }
        vTaskDelay(interval);
    }
}
#endif

static void speech_event_cb(esp_sr_rec_event_t event, esp_sr_evt_data_t data, void *user_data)
{
    (void)data;
    (void)user_data;
    if (event == ESP_SR_EVT_AWAKEN) {
        start_capture();
    } else if (event == ESP_SR_EVT_CMD_TIMEOUT) {
        finish_capture();
    }
}

static void factory_reset_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS((uint32_t)CONFIG_XZ_MUSIC_FACTORY_RESET_MS));
    if (!s_factory_reset_pending || !s_key2_down || !s_key3_down) {
        s_factory_reset_pending = false;
        vTaskDelete(NULL);
        return;
    }
    s_factory_reset_pending = false;
    ESP_LOGI(TAG, "K2+K3 factory reset: clearing NVS");
    Audio_Stop_Play();
    audio_pa_enable(false);
    set_rgb_mode(RGB_MODE_IDLE);
    xz_music_wifi_reset();
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
    vTaskDelete(NULL);
}

static void key_cb(key_id_t id, key_event_t event, void *user_data)
{
    (void)user_data;
    bool was_combo = s_factory_reset_combo;
    if (id == KEY_ID_10) {
        if (event == KEY_EVENT_PRESS) s_key2_down = true;
        if (event == KEY_EVENT_RELEASE) s_key2_down = false;
    } else if (id == KEY_ID_11) {
        if (event == KEY_EVENT_PRESS) s_key3_down = true;
        if (event == KEY_EVENT_RELEASE) s_key3_down = false;
    }
    if ((id == KEY_ID_10 || id == KEY_ID_11) &&
        s_key2_down && s_key3_down && !s_factory_reset_combo) {
        s_factory_reset_combo = true;
        s_factory_reset_pending = true;
        xTaskCreate(factory_reset_task, "factory-reset", 4096, NULL, 2, NULL);
        ESP_LOGI(TAG, "K2+K3 pressed; hold for factory reset");
        return;
    }
    if (was_combo) {
        if ((id == KEY_ID_10 || id == KEY_ID_11) && event == KEY_EVENT_RELEASE) {
            s_factory_reset_pending = false;
            if (!s_key2_down && !s_key3_down) s_factory_reset_combo = false;
        }
        return;
    }
    if (s_factory_reset_combo) return;
    if (id == KEY_ID_9) {
        if (event == KEY_EVENT_PRESS) start_capture();
        if (event == KEY_EVENT_RELEASE) finish_capture();
    } else if (id == KEY_ID_10) {
        if (event == KEY_EVENT_SHORT_PRESS) {
            Audio_Pause_Play();
            cJSON *reply = NULL;
            xz_music_api_player("pause", -1, &reply);
            xz_music_api_free_response(reply);
            set_rgb_mode(RGB_MODE_IDLE);
        } else if (event == KEY_EVENT_LONG_PRESS) {
            Audio_Resume_Play();
            cJSON *reply = NULL;
            xz_music_api_player("resume", -1, &reply);
            xz_music_api_free_response(reply);
            set_rgb_mode(RGB_MODE_PLAYING);
        }
    } else if (id == KEY_ID_11) {
        if (event == KEY_EVENT_SHORT_PRESS || event == KEY_EVENT_LONG_PRESS) {
            cJSON *reply = NULL;
            const char *action = event == KEY_EVENT_LONG_PRESS ? "previous" : "next";
            if (xz_music_api_player(action, -1, &reply) == ESP_OK && reply) {
                handle_command(reply);
            }
            xz_music_api_free_response(reply);
        }
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "starting xz_music ESP32-S3 audio firmware");

    xz_music_token_load();
    ESP_ERROR_CHECK(esp_board_init(16000, 2, 16));
    tca9555_driver_init();
    esp_sdcard_init("/sdcard", 10);
    Audio_Play_Init();
    RGB_Example();
    Speech_Init();
    Speech_register_callback(speech_event_cb);
    Speech_register_audio_callback(capture_audio_cb, NULL);

    s_capture = heap_caps_malloc(CAPTURE_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!s_capture) {
        ESP_LOGE(TAG, "capture buffer allocation failed");
        abort();
    }
    s_voice_queue = xQueueCreate(VOICE_QUEUE_LEN, sizeof(voice_event_t));
    xTaskCreate(voice_worker, "voice", 8192, NULL, 4, NULL);
    /* progress TLS allocation fails under current heap pressure; keep it disabled until memory is fixed */
    // xTaskCreate(progress_worker, "progress", 4096, NULL, 3, NULL);
    xTaskCreate(boot_state_worker, "boot-state", 8 * 1024, NULL, 2, NULL);
#if CONFIG_XZ_MUSIC_OTA_AUTO_CHECK
    xTaskCreate(ota_check_worker, "ota-check", 4096, NULL, 2, NULL);
#endif
    key_module_init(NULL);
    key_register_callback(key_cb);

    if (xz_music_wifi_start() != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi failed; device runs in local mode");
    }

    set_rgb_mode(RGB_MODE_IDLE);
    ESP_LOGI(TAG, "ready; wake word: 你好小智");
}
