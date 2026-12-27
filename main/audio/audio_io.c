#include "audio_io.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "bsp_board.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tca9555_driver.h"
#include "audio_driver.h"

static const char *TAG = "ltvox/audio";
static volatile bool s_tts_active;

bool audio_is_tts_playing(void)
{
    return s_tts_active;
}

void audio_pa_enable(bool enable)
{
    Set_EXIO(IO_EXPANDER_PIN_NUM_8, enable ? 1 : 0);
    vTaskDelay(pdMS_TO_TICKS(8));
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

esp_err_t audio_play_pcm16(const int16_t *samples, size_t count)
{
    if (!samples || count == 0) return ESP_OK;

    const size_t chunk = 1024;
    int16_t *stereo = malloc(chunk * 2 * sizeof(int16_t));
    if (!stereo) return ESP_ERR_NO_MEM;

    audio_pa_enable(true);
    esp_err_t err = ESP_OK;
    for (size_t i = 0; i < count; i += chunk) {
        size_t n = count - i;
        if (n > chunk) n = chunk;
        for (size_t j = 0; j < n; j++) {
            stereo[j * 2] = samples[i + j];
            stereo[j * 2 + 1] = samples[i + j];
        }
        err = esp_audio_play(stereo, (int)(n * 2 * sizeof(int16_t)), portMAX_DELAY);
        if (err != ESP_OK) break;
    }
    free(stereo);
    audio_pa_enable(false);
    return err;
}

esp_err_t audio_play_wav(const uint8_t *wav, size_t len)
{
    if (!wav || len < 44 || memcmp(wav, "RIFF", 4) != 0 || memcmp(wav + 8, "WAVE", 4) != 0) {
        return ESP_ERR_INVALID_ARG;
    }

    uint16_t channels = 0;
    uint16_t bits = 0;
    uint32_t rate = 0;
    size_t pos = 12;
    const uint8_t *pcm = NULL;
    size_t pcm_len = 0;

    while (pos + 8 <= len) {
        const uint8_t *chunk = wav + pos;
        uint32_t chunk_len = le32(chunk + 4);
        pos += 8;
        if (pos + chunk_len > len) break;
        if (memcmp(chunk, "fmt ", 4) == 0 && chunk_len >= 16) {
            channels = le16(chunk + 10);
            rate = le32(chunk + 12);
            bits = le16(chunk + 22);
        } else if (memcmp(chunk, "data", 4) == 0) {
            pcm = chunk + 8;
            pcm_len = chunk_len;
            break;
        }
        pos += chunk_len + (chunk_len & 1);
    }

    if (!pcm || channels == 0 || bits != 16 || rate != 16000) {
        ESP_LOGE(TAG, "unsupported WAV: channels=%u rate=%lu bits=%u", channels, (unsigned long)rate, bits);
        return ESP_ERR_NOT_SUPPORTED;
    }

    const int16_t *samples = (const int16_t *)pcm;
    size_t frames = pcm_len / (channels * sizeof(int16_t));
    ESP_LOGI(TAG, "WAV play: channels=%u rate=%lu bits=%u frames=%u",
             (unsigned)channels, (unsigned long)rate, (unsigned)bits,
             (unsigned)frames);
    bool was_mp3_running = Audio_Get_Current_State() == ESP_ASP_STATE_RUNNING;
    if (was_mp3_running) Audio_Pause_Play();
    s_tts_active = true;

    esp_err_t err;
    if (channels == 1) {
        err = audio_play_pcm16(samples, frames);
    } else {
        int16_t *stereo = malloc(1024 * 2 * sizeof(int16_t));
        if (!stereo) {
            err = ESP_ERR_NO_MEM;
        } else {
            audio_pa_enable(true);
            err = ESP_OK;
            for (size_t i = 0; i < frames; i += 1024) {
                size_t n = frames - i;
                if (n > 1024) n = 1024;
                for (size_t j = 0; j < n; j++) {
                    int16_t v = samples[(i + j) * channels];
                    stereo[j * 2] = v;
                    stereo[j * 2 + 1] = v;
                }
                err = esp_audio_play(stereo, (int)(n * 2 * sizeof(int16_t)), portMAX_DELAY);
                if (err != ESP_OK) break;
            }
            audio_pa_enable(false);
            free(stereo);
        }
    }

    s_tts_active = false;
    Audio_Handle_Tts_End(was_mp3_running);
    return err;
}
