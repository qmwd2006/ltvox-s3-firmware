#include "audio_driver.h"

#include "tca9555_driver.h"
#include "bsp_board.h"
#include "audio_io.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static const char *TAG = "audio play";


static uint8_t Volume = PLAYER_VOLUME;
static esp_asp_handle_t handle = NULL;

static volatile bool s_music_active;
static volatile uint32_t s_played_bytes;
static volatile uint32_t s_sample_rate;
static volatile uint8_t s_channels;
static volatile uint8_t s_bits;
static volatile uint32_t s_duration_ms;
static uint32_t s_file_size;
static volatile bool s_pending_stop;
static volatile bool s_pending_resume;
static volatile bool s_pending_play;
static volatile bool s_pending_pause;
static char s_pending_url[512];

static void Audio_PA_EN(void)
{
    Set_EXIO(IO_EXPANDER_PIN_NUM_8,true);
    vTaskDelay(pdMS_TO_TICKS(10));
}
static void Audio_PA_DIS(void)
{
    Set_EXIO(IO_EXPANDER_PIN_NUM_8,false);
    vTaskDelay(pdMS_TO_TICKS(10));
}

static int out_data_callback(uint8_t *data, int data_size, void *ctx)
{
    if (s_music_active && data_size > 0) {
        s_played_bytes += (uint32_t)data_size;
    }
    esp_audio_play((int16_t*)data,data_size,500 / portTICK_PERIOD_MS);
    return 0;
}

static int in_data_callback(uint8_t *data, int data_size, void *ctx)
{
    int ret = fread(data, 1, data_size, ctx);
    ESP_LOGD(TAG, "%s-%d,rd size:%d", __func__, __LINE__, ret);
    return ret;
}

static int mock_event_callback(esp_asp_event_pkt_t *event, void *ctx)
{
    if (event->type == ESP_ASP_EVENT_TYPE_MUSIC_INFO) 
    {
        esp_asp_music_info_t info = {0};
        memcpy(&info, event->payload, event->payload_size);
        ESP_LOGI(TAG, "Get info, rate:%d, channels:%d, bits:%d ,bitrate = %d", info.sample_rate, info.channels, info.bits,info.bitrate);
        s_sample_rate = info.sample_rate > 0 ? info.sample_rate : 16000;
        s_channels = info.channels > 0 ? info.channels : 2;
        s_bits = info.bits > 0 ? info.bits : 16;
        if (info.bitrate > 0 && s_file_size > 0) {
            s_duration_ms = (uint32_t)(((uint64_t)s_file_size * 8 * 1000) / info.bitrate);
        }
    } 
    else if (event->type == ESP_ASP_EVENT_TYPE_STATE) 
    {
        esp_asp_state_t st = 0;
        memcpy(&st, event->payload, event->payload_size);

        ESP_LOGI(TAG, "Get State, %d,%s", st, esp_audio_simple_player_state_to_str(st));
        if (st == ESP_ASP_STATE_FINISHED || st == ESP_ASP_STATE_ERROR) {
            s_music_active = false;
        }
    }
    return 0;
}


static void pipeline_init(void)
{
    esp_log_level_set("*", ESP_LOG_INFO);

    esp_asp_cfg_t cfg = {
        .in.cb = NULL,
        .in.user_ctx = NULL,
        .out.cb = out_data_callback,
        .out.user_ctx = NULL,
    };

    esp_gmf_err_t err = esp_audio_simple_player_new(&cfg, &handle);
    err = esp_audio_simple_player_set_event(handle, mock_event_callback, NULL);
}


esp_gmf_err_t Audio_Play_Music(const char* url)
{
    if (audio_is_tts_playing()) {
        strlcpy(s_pending_url, url ? url : "", sizeof(s_pending_url));
        s_pending_play = true;
        s_pending_resume = false;
        s_pending_stop = false;
        s_pending_pause = false;
        return ESP_OK;
    }
    s_pending_play = false;
    s_pending_resume = false;
    s_pending_stop = false;
    s_pending_pause = false;
    esp_audio_simple_player_stop(handle);
    s_music_active = false;
    s_played_bytes = 0;
    s_duration_ms = 0;
    s_file_size = 0;
    s_sample_rate = 0;
    s_channels = 0;
    s_bits = 0;
    if (url && strncmp(url, "file://", 7) == 0) {
        const char *path = url + 7;
        char fs_path[160];
        if (strncmp(path, "sdcard/", 7) == 0) {
            snprintf(fs_path, sizeof(fs_path), "/%s", path);
        } else {
            strlcpy(fs_path, path, sizeof(fs_path));
        }
        struct stat st;
        if (stat(fs_path, &st) == 0 && st.st_size > 0) {
            s_file_size = (uint32_t)st.st_size;
        }
    }
    s_music_active = true;
    esp_gmf_err_t err = esp_audio_simple_player_run(handle, url, NULL);
    if (err != ESP_GMF_ERR_OK) s_music_active = false;
    Audio_PA_EN();
    return err;
}

esp_gmf_err_t Audio_Stop_Play(void)
{
    if (audio_is_tts_playing()) {
        s_pending_stop = true;
        s_pending_resume = false;
        s_pending_play = false;
        s_pending_pause = false;
        return ESP_OK;
    }
    s_pending_stop = false;
    s_pending_pause = false;
    s_music_active = false;
    esp_gmf_err_t err = esp_audio_simple_player_stop(handle);
    Audio_PA_DIS();
    return err;
}

esp_gmf_err_t Audio_Resume_Play(void)
{
    if (audio_is_tts_playing()) {
        s_pending_stop = false;
        s_pending_resume = true;
        s_pending_play = false;
        s_pending_pause = false;
        return ESP_OK;
    }
    s_pending_resume = false;
    s_pending_pause = false;
    esp_gmf_err_t err = esp_audio_simple_player_resume(handle);
    Audio_PA_EN();
    return err;
}

esp_gmf_err_t Audio_Pause_Play(void)
{
    if (audio_is_tts_playing()) {
        s_pending_resume = false;
        s_pending_play = false;
        s_pending_pause = true;
        return ESP_OK;
    }
    s_pending_resume = false;
    esp_gmf_err_t err = esp_audio_simple_player_pause(handle);
    Audio_PA_DIS();
    return err;
}

esp_asp_state_t Audio_Get_Current_State(void) 
{
    esp_asp_state_t state;
    esp_gmf_err_t err = esp_audio_simple_player_get_state(handle, &state);
    if (err != ESP_GMF_ERR_OK) {
        ESP_LOGE("AUDIO", "Get state failed: %d", err);
        return ESP_ASP_STATE_ERROR;
    }
    return state;
}


void Audio_Handle_Tts_End(bool was_mp3_running)
{
    if (s_pending_stop) {
        s_pending_stop = false;
        s_pending_resume = false;
        s_pending_play = false;
        s_pending_pause = false;
        Audio_Stop_Play();
        return;
    }
    if (s_pending_pause) {
        s_pending_pause = false;
        s_pending_resume = false;
        return;
    }
    if (s_pending_play) {
        char url[512];
        strlcpy(url, s_pending_url, sizeof(url));
        s_pending_play = false;
        s_pending_resume = false;
        Audio_Play_Music(url);
        return;
    }
    if (s_pending_resume || was_mp3_running) {
        s_pending_resume = false;
        Audio_Resume_Play();
    }
}

uint32_t Audio_Get_PlayedMs(void)
{
    uint32_t rate = s_sample_rate ? s_sample_rate : 16000;
    uint32_t channels = s_channels ? s_channels : 2;
    uint32_t bits = s_bits ? s_bits : 16;
    uint32_t bytes_per_sec = rate * channels * (bits / 8);
    if (bytes_per_sec == 0) return 0;
    return (uint32_t)(((uint64_t)s_played_bytes * 1000) / bytes_per_sec);
}

uint32_t Audio_Get_DurationMs(void)
{
    return s_duration_ms;
}

bool Audio_Is_MusicActive(void)
{
    return s_music_active;
}

void Audio_Play_Init(void) 
{
    pipeline_init();
}

void Volume_Adjustment(uint8_t Vol)
{
    if(Vol > Volume_MAX )
    {
        printf("Audio : The volume value is incorrect. Please enter 0 to 21\r\n");
    }
    else  
    {
        esp_audio_set_play_vol(Vol);
        Volume = Vol;
    }
}

uint8_t get_audio_volume(void)
{
    return Volume;
}