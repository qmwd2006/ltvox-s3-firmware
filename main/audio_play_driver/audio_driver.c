#include "audio_driver.h"

#include "tca9555_driver.h"
#include "bsp_board.h"
#include "audio_io.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "sdkconfig.h"
#include "token.h"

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
static volatile bool s_pending_stream;
static char s_pending_url[512];
static char s_pending_stream_url[512];
static esp_http_client_handle_t s_stream_client;
static char s_stream_url[512];
static uint32_t s_stream_total;
static uint32_t s_stream_read;
static uint8_t s_stream_retries;
static uint32_t s_rs_phase;
static uint32_t s_out_calls;
static uint32_t s_in_calls;
static uint32_t s_event_calls;

static void Audio_PA_EN(void)
{
    ESP_LOGI(TAG, "PA_EN");
    Set_EXIO(IO_EXPANDER_PIN_NUM_8,true);
    vTaskDelay(pdMS_TO_TICKS(10));
}
static void Audio_PA_DIS(void)
{
    ESP_LOGI(TAG, "PA_DIS");
    Set_EXIO(IO_EXPANDER_PIN_NUM_8,false);
    vTaskDelay(pdMS_TO_TICKS(10));
}

static int out_data_callback(uint8_t *data, int data_size, void *ctx)
{
    (void)ctx;
    if (!s_music_active || !data || data_size < 4) return 0;

    const int16_t *src = (const int16_t *)data;
    size_t in_frames = (size_t)data_size / (2 * sizeof(int16_t));
    if (in_frames == 0) return 0;

    int16_t *dst = malloc(in_frames * 2 * sizeof(int16_t));
    if (!dst) {
        ESP_LOGE(TAG, "out cb malloc %u bytes failed",
                 (unsigned)(in_frames * 2 * sizeof(int16_t)));
        return 0;
    }

    const uint32_t src_rate = 44100;
    const uint32_t dst_rate = 16000;
    const uint32_t step_q16 = (uint32_t)(((uint64_t)src_rate << 16) / dst_rate);
    uint64_t pos_q16 = s_rs_phase;
    const uint64_t end_q16 = (uint64_t)in_frames << 16;
    size_t out_frames = 0;
    uint32_t peak = 0;
    for (size_t k = 0; k < in_frames; k++) {
        int32_t l = src[k * 2];
        int32_t r = src[k * 2 + 1];
        if (l < 0) l = -l;
        if (r < 0) r = -r;
        uint32_t v = l > r ? (uint32_t)l : (uint32_t)r;
        if (v > peak) peak = v;
    }

    while (pos_q16 < end_q16 && out_frames < in_frames) {
        size_t i = (size_t)(pos_q16 >> 16);
        uint32_t frac = (uint32_t)(pos_q16 & 0xffffu);
        int32_t l = src[i * 2];
        int32_t r = src[i * 2 + 1];
        if (i + 1 < in_frames) {
            int32_t ln = src[(i + 1) * 2];
            int32_t rn = src[(i + 1) * 2 + 1];
            l += (int32_t)(((int64_t)(ln - l) * frac) >> 16);
            r += (int32_t)(((int64_t)(rn - r) * frac) >> 16);
        }
        dst[out_frames * 2] = (int16_t)l;
        dst[out_frames * 2 + 1] = (int16_t)r;
        out_frames++;
        pos_q16 += step_q16;
    }

    s_rs_phase = (uint32_t)(pos_q16 - end_q16);
    s_sample_rate = dst_rate;
    s_channels = 2;
    s_bits = 16;
    int out_bytes = (int)(out_frames * 2 * sizeof(int16_t));
    s_out_calls++;
    if (s_out_calls <= 5 || (s_out_calls % 20) == 1) {
        ESP_LOGI(TAG,
                 "out#%u in=%d in_frames=%u out_frames=%u phase=%u rate=%u->%u peak=%u play_bytes=%d active=%d stream=%u/%u",
                 (unsigned)s_out_calls, data_size, (unsigned)in_frames,
                 (unsigned)out_frames, (unsigned)s_rs_phase,
                 (unsigned)src_rate, (unsigned)dst_rate, (unsigned)peak,
                 out_bytes, s_music_active ? 1 : 0,
                 (unsigned)s_stream_read, (unsigned)s_stream_total);
    }
    if (out_frames > 0) {
        if (s_music_active) s_played_bytes += (uint32_t)out_bytes;
        esp_audio_play(dst, out_bytes, 500 / portTICK_PERIOD_MS);
    }
    free(dst);
    return 0;
}

static void close_stream(void)
{
    if (s_stream_client) {
        esp_http_client_close(s_stream_client);
        esp_http_client_cleanup(s_stream_client);
        s_stream_client = NULL;
    }
}

static esp_err_t open_stream_client(const char *url, uint32_t start,
                                    esp_http_client_handle_t *out, int *content_len, int *status)
{
    *out = NULL;
    *content_len = -1;
    *status = 0;
    esp_http_client_config_t http_cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 30000,
        .buffer_size = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) return ESP_ERR_NO_MEM;
    esp_http_client_set_header(client, "X-Device-Id", CONFIG_LTVOX_DEVICE_ID);
    const char *token = ltvox_token();
    if (token[0] != '\0') {
        char auth[160];
        snprintf(auth, sizeof(auth), "Bearer %s", token);
        esp_http_client_set_header(client, "Authorization", auth);
    }
    if (start > 0) {
        char range[32];
        snprintf(range, sizeof(range), "bytes=%u-", (unsigned)start);
        esp_http_client_set_header(client, "Range", range);
    }
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(client);
        return err;
    }
    *content_len = esp_http_client_fetch_headers(client);
    *status = esp_http_client_get_status_code(client);
    if (*status != 200 && *status != 206) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }
    if (start > 0 && *status == 200) {
        ESP_LOGE(TAG, "stream server ignored Range");
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }
    *out = client;
    ESP_LOGI(TAG, "stream client open ok: status=%d content=%d start=%u",
             *status, *content_len, (unsigned)start);
    return ESP_OK;
}

static int in_data_callback(uint8_t *data, int data_size, void *ctx)
{
    int ret;
    if (s_stream_client) {
        ret = esp_http_client_read(s_stream_client, (char *)data, data_size);
        s_in_calls++;
        if (s_in_calls <= 5 || (s_in_calls % 50) == 1) {
            ESP_LOGI(TAG, "in#%u request=%d got=%d total=%u/%u",
                     (unsigned)s_in_calls, data_size, ret,
                     (unsigned)s_stream_read, (unsigned)s_stream_total);
        }
        if (ret > 0) {
            s_stream_read += (uint32_t)ret;
            s_stream_retries = 0;
            return ret;
        }
        if (ret == 0 && (s_stream_total == 0 || s_stream_read >= s_stream_total)) {
            ESP_LOGI(TAG, "stream EOF: read=%u total=%u",
                     (unsigned)s_stream_read, (unsigned)s_stream_total);
            return 0;
        }
        if (s_stream_retries >= 3) {
            ESP_LOGE(TAG, "stream read retry exhausted: read=%u/%u ret=%d",
                     (unsigned)s_stream_read, (unsigned)s_stream_total, ret);
            return ret < 0 ? ret : 0;
        }
        s_stream_retries++;
        ESP_LOGW(TAG, "stream read failed at %u/%u; reconnecting", s_stream_read, s_stream_total);
        close_stream();
        esp_http_client_handle_t client = NULL;
        int content_len = 0, status = 0;
        if (open_stream_client(s_stream_url, s_stream_read, &client, &content_len, &status) != ESP_OK) {
            ESP_LOGE(TAG, "stream reconnect failed HTTP %d", status);
            return ret < 0 ? ret : 0;
        }
        s_stream_client = client;
        ret = esp_http_client_read(s_stream_client, (char *)data, data_size);
        ESP_LOGD(TAG, "%s-%d,reconnect size:%d", __func__, __LINE__, ret);
        if (ret > 0) {
            s_stream_read += (uint32_t)ret;
            return ret;
        }
        return ret;
    }
    ret = fread(data, 1, data_size, ctx);
    ESP_LOGD(TAG, "%s-%d,rd size:%d", __func__, __LINE__, ret);
    return ret;
}

static int mock_event_callback(esp_asp_event_pkt_t *event, void *ctx)
{
    (void)ctx;
    s_event_calls++;
    if (s_event_calls <= 12) {
        ESP_LOGI(TAG, "event#%u type=%d payload=%d",
                 (unsigned)s_event_calls, event ? (int)event->type : -1,
                 event ? event->payload_size : 0);
    }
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
            close_stream();
        }
    }
    return 0;
}


static void pipeline_init(void)
{
    esp_log_level_set("*", ESP_LOG_INFO);

    esp_asp_cfg_t cfg = {
        .in.cb = in_data_callback,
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
        s_pending_stream = false;
        return ESP_OK;
    }
    s_pending_play = false;
    s_pending_stream = false;
    s_pending_resume = false;
    s_pending_stop = false;
    s_pending_pause = false;
    esp_audio_simple_player_stop(handle);
    close_stream();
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

esp_gmf_err_t Audio_Play_Stream(const char *path)
{
    if (audio_is_tts_playing()) {
        strlcpy(s_pending_stream_url, path ? path : "", sizeof(s_pending_stream_url));
        s_pending_stream = true;
        s_pending_play = false;
        s_pending_resume = false;
        s_pending_stop = false;
        s_pending_pause = false;
        return ESP_OK;
    }

    s_pending_stream = false;
    s_pending_play = false;
    s_pending_resume = false;
    s_pending_stop = false;
    s_pending_pause = false;
    esp_audio_simple_player_stop(handle);
    close_stream();

    s_music_active = false;
    s_played_bytes = 0;
    s_duration_ms = 0;
    s_file_size = 0;
    s_sample_rate = 0;
    s_channels = 0;
    s_bits = 0;

    char url[512];
    const char *base = CONFIG_LTVOX_SERVER_URL;
    if (strncmp(path, "http://", 7) == 0 || strncmp(path, "https://", 8) == 0) {
        strlcpy(url, path, sizeof(url));
    } else {
        size_t base_len = strlen(base);
        if (base_len > 0 && base[base_len - 1] == '/') base_len--;
        snprintf(url, sizeof(url), "%.*s%s", (int)base_len, base, path);
    }

    esp_http_client_handle_t client = NULL;
    int content_len = -1;
    int status = 0;
    esp_err_t err = open_stream_client(url, 0, &client, &content_len, &status);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "stream open failed: %s HTTP %d", esp_err_to_name(err), status);
        return ESP_FAIL;
    }
    strlcpy(s_stream_url, url, sizeof(s_stream_url));
    s_stream_total = content_len > 0 ? (uint32_t)content_len : 0;
    s_stream_read = 0;
    s_stream_retries = 0;
    s_file_size = s_stream_total;
    s_stream_client = client;
    s_music_active = true;
    s_rs_phase = 0;
    s_out_calls = 0;
    s_in_calls = 0;
    s_event_calls = 0;
    ESP_LOGI(TAG, "Audio_Play_Stream begin path=%s content=%d status=%d",
             path ? path : "", content_len, status);

    esp_asp_music_info_t music_info = {
        .sample_rate = 44100,
        .bitrate = 128000,
        .channels = 2,
        .bits = 16,
    };
    err = esp_audio_simple_player_run(handle, "raw://stream/current.mp3", &music_info);
    ESP_LOGI(TAG, "Audio_Play_Stream run result=%d active=%d",
             (int)err, s_music_active ? 1 : 0);
    if (err != ESP_GMF_ERR_OK) {
        ESP_LOGE(TAG, "stream play failed: %d", err);
        s_music_active = false;
        close_stream();
        Audio_PA_DIS();
        return err;
    }
    Audio_PA_EN();
    ESP_LOGI(TAG, "Audio_Play_Stream PA enabled");
    return ESP_OK;
}

esp_gmf_err_t Audio_Stop_Play(void)
{
    if (audio_is_tts_playing()) {
        s_pending_stop = true;
        s_pending_resume = false;
        s_pending_play = false;
        s_pending_pause = false;
        s_pending_stream = false;
        return ESP_OK;
    }
    s_pending_stop = false;
    s_pending_pause = false;
    s_pending_stream = false;
    s_music_active = false;
    esp_gmf_err_t err = esp_audio_simple_player_stop(handle);
    close_stream();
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
        s_pending_stream = false;
        return ESP_OK;
    }
    s_pending_resume = false;
    s_pending_pause = false;
    s_pending_stream = false;
    ESP_LOGI(TAG, "Audio_Resume_Play active=%d", s_music_active ? 1 : 0);
    esp_gmf_err_t err = esp_audio_simple_player_resume(handle);
    Audio_PA_EN();
    ESP_LOGI(TAG, "Audio_Resume_Play result=%d", (int)err);
    return err;
}

esp_gmf_err_t Audio_Pause_Play(void)
{
    if (audio_is_tts_playing()) {
        s_pending_resume = false;
        s_pending_play = false;
        s_pending_stream = false;
        s_pending_pause = true;
        return ESP_OK;
    }
    s_pending_resume = false;
    s_pending_stream = false;
    ESP_LOGI(TAG, "Audio_Pause_Play active=%d", s_music_active ? 1 : 0);
    esp_gmf_err_t err = esp_audio_simple_player_pause(handle);
    Audio_PA_DIS();
    ESP_LOGI(TAG, "Audio_Pause_Play result=%d", (int)err);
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
    ESP_LOGI(TAG, "TTS end: was_mp3=%d pending stop=%d pause=%d stream=%d play=%d resume=%d",
             was_mp3_running ? 1 : 0, s_pending_stop ? 1 : 0,
             s_pending_pause ? 1 : 0, s_pending_stream ? 1 : 0,
             s_pending_play ? 1 : 0, s_pending_resume ? 1 : 0);
    if (s_pending_stop) {
        s_pending_stop = false;
        s_pending_resume = false;
        s_pending_play = false;
        s_pending_pause = false;
        s_pending_stream = false;
        Audio_Stop_Play();
        return;
    }
    if (s_pending_pause) {
        s_pending_pause = false;
        s_pending_resume = false;
        return;
    }
    if (s_pending_stream) {
        char url[512];
        strlcpy(url, s_pending_stream_url, sizeof(url));
        s_pending_stream = false;
        s_pending_resume = false;
        Audio_Play_Stream(url);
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