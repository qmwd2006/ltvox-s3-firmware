#include "xz_music_protocol.h"
#include "xz_music_auth.h"
#include "ota_error_wav.h"

#include "board.h"
#include "application.h"
#include "settings.h"
#include "system_info.h"
#include <http.h>
#include <cJSON.h>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <esp_app_desc.h>
#include <algorithm>
#include <atomic>
#include <cstring>

#define TAG "XzMusicProtocol"

// Derive the service origin from the OTA URL configured during Wi-Fi setup.
static std::string xz_music_origin_from_url(const std::string& raw) {
    std::string origin;
    size_t x_end = std::string::npos;
    for (size_t i = 0; i + 2 < raw.size(); ++i) {
        if (raw[i] == ':' && raw[i + 1] == '/' && raw[i + 2] == '/') {
            x_end = i + 3;
            break;
        }
    }
    size_t start = (x_end == std::string::npos) ? 0 : x_end;
    size_t end = raw.size();
    for (size_t i = start; i < raw.size(); ++i) {
        if (raw[i] == '/' || raw[i] == '?' || raw[i] == '#') {
            end = i;
            break;
        }
    }
    for (size_t i = 0; i < end; ++i) origin.push_back(raw[i]);
    return origin;
}

static std::string xz_music_server_from_ota() {
    Settings wifi("wifi", false);
    std::string ota = wifi.GetString("ota_url");
    if (ota.empty()) {
        ota = CONFIG_OTA_URL;
    }
    return xz_music_origin_from_url(ota);
}

static std::string xz_music_ws_url(const std::string& base) {
    std::string url = base;
    if (url.rfind("https://", 0) == 0) {
        url = "wss://" + url.substr(8);
    } else if (url.rfind("http://", 0) == 0) {
        url = "ws://" + url.substr(7);
    }
    while (!url.empty() && url.back() == '/') url.pop_back();
    return url + "/api/device/ws";
}

static std::string xz_music_current_firmware_version() {
    Settings settings("xz_music", false);
    std::string version = settings.GetString("fota_version");
    if (version.empty()) {
        const esp_app_desc_t* desc = esp_app_get_description();
        if (desc && desc->version[0] != '\0') {
            version = desc->version;
        }
    }
    return version;
}

static std::string xz_music_media_url(const std::string& base, const std::string& raw) {
    if (!raw.empty() && raw[0] == '/') {
        return base + raw;
    }
    return raw;
}
#if !defined(CONFIG_XZ_MUSIC_DEVICE_ID)
#define CONFIG_XZ_MUSIC_DEVICE_ID "waveshare-s3-audio-01"
#endif
#if !defined(CONFIG_XZ_MUSIC_DEFAULT_DEVICE_TOKEN)
#define CONFIG_XZ_MUSIC_DEFAULT_DEVICE_TOKEN "xz-music-public-default-device-token"
#endif

static std::string xz_music_mac_device_id() {
    std::string mac = SystemInfo::GetMacAddress();
    std::string hex;
    for (size_t i = 0; i < mac.size(); ++i) {
        const char ch = mac[i];
        if (ch >= '0' && ch <= '9') {
            hex.push_back(ch);
        } else if (ch >= 'a' && ch <= 'f') {
            hex.push_back(ch);
        } else if (ch >= 'A' && ch <= 'F') {
            hex.push_back(static_cast<char>(ch - 'A' + 'a'));
        }
    }
    if (hex.size() >= 4) {
        std::string id("waveshare-s3-audio-");
        for (size_t i = hex.size() - 4; i < hex.size(); ++i) {
            id.push_back(hex[i]);
        }
        return id;
    }
    return std::string(CONFIG_XZ_MUSIC_DEVICE_ID);
}

std::string xz_music_auth_token() {
    Settings settings("xz_music", false);
    std::string token = settings.GetString("device_token");
    if (token.empty()) {
        token = CONFIG_XZ_MUSIC_DEFAULT_DEVICE_TOKEN;
    }
    return token;
}

std::string xz_music_auth_device_id() {
    Settings settings("xz_music", false);
    std::string device_id = settings.GetString("device_id");
    if (device_id.empty()) {
        device_id = xz_music_mac_device_id();
    }
    return device_id;
}

// Dynamic single-upload voice endpoint parameters (16 kHz mono, captured as u-law,
// uploaded as PCM16 for better ASR accuracy).
static constexpr size_t kXzMusicMaxUploadSamples = 96000u;      // 6.0 s absolute max
static constexpr size_t kXzMusicPreRollSamples = 6400u;         // 0.4 s pre-roll
static constexpr size_t kXzMusicTrailingSilenceSamples = 4800u; // 0.30 s trailing silence
static constexpr size_t kXzMusicEnergySilenceSamples = 4800u;   // 0.30 s energy silence cutoff
static constexpr size_t kXzMusicMinSpeechSamples = 6400u;       // 0.4 s minimum speech
static constexpr int32_t kXzMusicInputGain = 4;

static int32_t xz_music_ulaw_mag(int32_t code7) {
    const int32_t exp = code7 >> 4;
    const int32_t mant = code7 & 0x0f;
    const int32_t t = (((mant << 3) + 0x84) << exp) - 0x84;
    return t;
}

static uint8_t xz_music_ulaw_encode(int16_t sample) {
    int32_t v = static_cast<int32_t>(sample) * kXzMusicInputGain;
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    const int32_t sign = v < 0 ? 0x80 : 0;
    int32_t mag = v < 0 ? -v : v;
    if (mag > 32124) mag = 32124;
    int32_t lo = 0;
    int32_t hi = 127;
    while (lo < hi) {
        const int32_t mid = (lo + hi) / 2;
        if (xz_music_ulaw_mag(mid) < mag) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    int32_t best = lo;
    if (lo > 0) {
        const int32_t before = xz_music_ulaw_mag(lo - 1);
        const int32_t after = xz_music_ulaw_mag(lo);
        if (mag - before <= after - mag) best = lo - 1;
    }
    const uint8_t ulaw = static_cast<uint8_t>((~(sign | best)) & 0xff);
    return ulaw;
}

static int16_t xz_music_ulaw_decode(uint8_t ulaw) {
    const int32_t code7 = static_cast<int32_t>((~ulaw) & 0x7fu);
    int32_t mag = xz_music_ulaw_mag(code7);
    mag = mag / kXzMusicInputGain;
    if (mag > 32767) mag = 32767;
    const bool neg = (ulaw & 0x80u) == 0;
    return static_cast<int16_t>(neg ? -mag : mag);
}

// Simple speech AGC: normalize each frame toward peak 7000 before the fixed x4
// u-law encoder gain, reducing quiet-speech loss and input clipping.
static int32_t g_xz_music_agc_gain_q10 = 1024;
static uint32_t g_xz_music_agc_clipped = 0;
static int32_t g_xz_music_agc_peak = 0;
static int32_t g_xz_music_dc_in = 0;
static int32_t g_xz_music_dc_out = 0;
static int32_t g_xz_music_noise_abs = 80;
static size_t g_xz_music_energy_silence_samples = 0;

static void xz_music_agc_reset() {
    g_xz_music_agc_gain_q10 = 1024;
    g_xz_music_agc_clipped = 0;
    g_xz_music_agc_peak = 0;
    g_xz_music_dc_in = 0;
    g_xz_music_dc_out = 0;
    g_xz_music_noise_abs = 80;
    g_xz_music_energy_silence_samples = 0;
}

static int32_t xz_music_pcm_abs_mean(const int16_t* pcm, size_t n) {
    int64_t sum = 0;
    for (size_t i = 0; i < n; ++i) {
        sum += pcm[i] < 0 ? -static_cast<int64_t>(pcm[i]) : static_cast<int64_t>(pcm[i]);
    }
    return n > 0 ? static_cast<int32_t>(sum / static_cast<int64_t>(n)) : 0;
}

static void xz_music_append_encoded(std::string& out, const int16_t* pcm, size_t n) {
    int32_t frame_peak = 0;
    for (size_t i = 0; i < n; ++i) {
        const int32_t v = pcm[i] < 0 ? -static_cast<int32_t>(pcm[i]) : static_cast<int32_t>(pcm[i]);
        if (v > frame_peak) frame_peak = v;
    }
    if (frame_peak > g_xz_music_agc_peak) g_xz_music_agc_peak = frame_peak;
    int32_t target_gain = frame_peak > 600 ? (7000 << 10) / frame_peak : 4096;
    if (target_gain < 512) target_gain = 512;
    if (target_gain > 4096) target_gain = 4096;
    if (target_gain < g_xz_music_agc_gain_q10) {
        g_xz_music_agc_gain_q10 = (g_xz_music_agc_gain_q10 * 3 + target_gain) / 4;
    } else {
        g_xz_music_agc_gain_q10 = (g_xz_music_agc_gain_q10 * 31 + target_gain) / 32;
    }
    for (size_t i = 0; i < n; ++i) {
        // One-pole DC blocker removes mic DC/low-frequency bias before AGC.
        const int32_t x = static_cast<int32_t>(pcm[i]);
        const int32_t y = x - g_xz_music_dc_in + ((g_xz_music_dc_out * 63) >> 6);
        g_xz_music_dc_in = x;
        g_xz_music_dc_out = y;
        int32_t v = (y * g_xz_music_agc_gain_q10) >> 10;
        if (v > 8191) {
            v = 8191;
            ++g_xz_music_agc_clipped;
        } else if (v < -8191) {
            v = -8191;
            ++g_xz_music_agc_clipped;
        }
        out.push_back(static_cast<char>(xz_music_ulaw_encode(static_cast<int16_t>(v))));
    }
}

XzMusicProtocol::XzMusicProtocol() {
    server_url_ = xz_music_server_from_ota();
    token_ = xz_music_auth_token();
    device_id_ = xz_music_auth_device_id();
    session_id_ = device_id_;
    server_sample_rate_ = 16000;
    server_frame_duration_ = 60;
}

bool XzMusicProtocol::Start() {
    if (on_connected_) {
        on_connected_();
    }
    ESP_LOGI(TAG, "XzMusic protocol started, device_id=%s token=%s", device_id_.c_str(),
             token_.empty() ? "missing" : "set");
    EnsureControlChannel();
    Application::GetInstance().Schedule([this]() { SyncTimeOnline(); });
    return true;
}

void XzMusicProtocol::EnsureControlChannel() {
    std::shared_ptr<WebSocket> existing;
    {
        std::lock_guard<std::mutex> lock(ws_ptr_mutex_);
        existing = control_ws_;
    }
    if (existing && existing->IsConnected()) {
        ws_connected_ = true;
        return;
    }
    auto network = Board::GetInstance().GetNetwork();
    if (!network) return;
    std::shared_ptr<WebSocket> ws = network->CreateWebSocket(1);
    if (!ws) return;
    if (!token_.empty()) {
        const std::string auth = "Bearer " + token_;
        ws->SetHeader("Authorization", auth.c_str());
    }
    ws->SetHeader("X-Device-Id", device_id_.c_str());
    ws->OnData([this](const char* data, size_t len, bool binary) {
        HandleWsMessage(data, len, binary);
    });
    std::weak_ptr<WebSocket> weak_ws = ws;
    ws->OnPing([weak_ws](const char* data, size_t len) {
        Application::GetInstance().Schedule([weak_ws, payload = std::string(data, len)]() {
            if (auto locked = weak_ws.lock()) {
                locked->SendPong(payload.data(), payload.size());
            }
        });
    });
    ws->OnDisconnected([this]() { ws_connected_ = false; });
    const std::string url = xz_music_ws_url(server_url_);
    auto connected = ws->Connect(url.c_str());
    if (!connected) {
        ESP_LOGW(TAG, "control websocket connect failed: %s",
                 connected.error().ToString().c_str());
        ws_connected_ = false;
        std::lock_guard<std::mutex> lock(ws_ptr_mutex_);
        control_ws_.reset();
        return;
    }
    {
        std::lock_guard<std::mutex> lock(ws_ptr_mutex_);
        control_ws_ = ws;
    }
    ws_connected_ = true;
    last_ws_heartbeat_seconds_ = esp_timer_get_time() / 1000000u;
    ESP_LOGI(TAG, "control websocket connected: %s", url.c_str());
}

std::shared_ptr<WebSocket> XzMusicProtocol::GetControlWs() {
    std::lock_guard<std::mutex> lock(ws_ptr_mutex_);
    return control_ws_;
}

bool XzMusicProtocol::SendWsText(const std::string& text) {
    auto ws = GetControlWs();
    if (!ws || !ws->IsConnected()) {
        ws_connected_ = false;
        return false;
    }
    std::lock_guard<std::mutex> lock(ws_send_mutex_);
    if (!ws->Send(text)) {
        ws_connected_ = false;
        return false;
    }
    return true;
}

void XzMusicProtocol::Tick() {
    auto ws = GetControlWs();
    if (!ws || !ws->IsConnected()) {
        ws_connected_ = false;
        return;
    }
    ws_connected_ = true;
    const uint32_t now_s = esp_timer_get_time() / 1000000u;
    if (now_s >= last_ws_heartbeat_seconds_ + 30u) {
        last_ws_heartbeat_seconds_ = now_s;
        if (!SendWsText("{\"type\":\"heartbeat\"}")) {
            ws_connected_ = false;
        }
    }
}

void XzMusicProtocol::HandleWsMessage(const char* data, size_t len, bool binary) {
    if (binary || !data || len == 0) return;
    std::string text(data, len);
    Application::GetInstance().Schedule([this, text = std::move(text)]() {
        HandleWsText(text);
    });
}

void XzMusicProtocol::HandleWsText(const std::string& text) {
    cJSON* root = cJSON_Parse(text.c_str());
    if (!root) return;
    auto type = cJSON_GetObjectItem(root, "type");
    if (type && cJSON_IsString(type)) {
        const std::string kind(type->valuestring);
        if (kind == "player_command") {
            ApplyResponseJson(root);
        } else if (kind == "reply") {
            auto reply_url = cJSON_GetObjectItem(root, "reply_url");
            if (reply_url && cJSON_IsString(reply_url) && reply_url->valuestring[0]) {
                PlayWavUrl(std::string(reply_url->valuestring));
            }
        } else if (kind == "voice_result") {
            auto result = cJSON_GetObjectItem(root, "result");
            if (result && cJSON_IsObject(result)) {
                ApplyResponseJson(result);
            }
        } else if (kind == "voice_error") {
            auto error = cJSON_GetObjectItem(root, "error");
            ESP_LOGW(TAG, "ws voice error: %s",
                     error && cJSON_IsString(error) ? error->valuestring : "unknown");
        } else if (kind == "pong") {
            ws_connected_ = true;
        }
    }
    cJSON_Delete(root);
}

bool XzMusicProtocol::OpenAudioChannel() {
    channel_open_ = true;
    if (on_audio_channel_opened_) {
        on_audio_channel_opened_();
    }
    return true;
}

void XzMusicProtocol::CloseAudioChannel(bool send_goodbye) {
    if (channel_open_ && send_goodbye) {
        SendText("{\"type\":\"listen\",\"state\":\"stop\"}");
    }
    channel_open_ = false;
    if (on_audio_channel_closed_) {
        on_audio_channel_closed_();
    }
}

bool XzMusicProtocol::SendAudio(std::unique_ptr<AudioStreamPacket> packe) {
    if (!packe) return true;
    if (!capturing_ || packe->pcm.empty()) return true;
    const int16_t* data = packe->pcm.data();
    const size_t n = packe->pcm.size();
    if (ws_voice_active_) {
        auto ws = GetControlWs();
        bool sent = false;
        if (ws && ws->IsConnected()) {
            std::lock_guard<std::mutex> lock(ws_send_mutex_);
            sent = ws->Send(reinterpret_cast<const char*>(data),
                            n * sizeof(int16_t), true);
        }
        if (!sent) {
            ws_voice_active_ = false;
            ws_connected_ = false;
        }
    }
    const int32_t avg_abs = xz_music_pcm_abs_mean(data, n);
    if (!vad_started_) {
        // Learn the background level from pre-roll while no speech is active.
        if (n > 0) {
            g_xz_music_noise_abs = (g_xz_music_noise_abs * 7 + avg_abs) / 8;
            if (g_xz_music_noise_abs < 20) g_xz_music_noise_abs = 20;
            if (g_xz_music_noise_abs > 2000) g_xz_music_noise_abs = 2000;
        }
        g_xz_music_energy_silence_samples = 0;
        // Keep the newest pre-roll losslessly; speech data is never dropped
        // once vad_started_ is set.
        for (size_t i = 0; i < n; ++i) {
            preroll_.push_back(xz_music_ulaw_encode(data[i]));
        }
        if (preroll_.size() > kXzMusicPreRollSamples) {
            const size_t drop = preroll_.size() - kXzMusicPreRollSamples;
            preroll_.erase(preroll_.begin(), preroll_.begin() + drop);
        }
        return true;
    }
    xz_music_append_encoded(wav_body_, data, n);
    speech_samples_ += n;
    if (vad_end_pending_) {
        vad_end_samples_ += n;
    }
    if (speech_samples_ >= kXzMusicMaxUploadSamples) {
        vad_started_ = false;
        vad_end_pending_ = false;
        capturing_ = false;
        ESP_LOGI(TAG, "VAD max: stop listening samples=%u", static_cast<unsigned>(speech_samples_));
        Application::GetInstance().StopListening();
        return true;
    }
    // Dynamic energy endpoint: if VAD stays latched by background noise,
    // stop after 0.30s of clearly low-energy audio following real speech.
    if (speech_samples_ >= kXzMusicMinSpeechSamples) {
        const int32_t energy_threshold = g_xz_music_noise_abs * 3 > 120 ? g_xz_music_noise_abs * 3 : 120;
        if (avg_abs <= energy_threshold) {
            g_xz_music_energy_silence_samples += n;
        } else {
            g_xz_music_energy_silence_samples = 0;
        }
        if (g_xz_music_energy_silence_samples >= kXzMusicEnergySilenceSamples) {
            g_xz_music_energy_silence_samples = 0;
            vad_started_ = false;
            vad_end_pending_ = false;
            capturing_ = false;
            ESP_LOGI(TAG, "VAD energy end: stop listening speech=%u avg=%d threshold=%d",
                     static_cast<unsigned>(speech_samples_), avg_abs, energy_threshold);
            Application::GetInstance().StopListening();
            return true;
        }
    } else {
        g_xz_music_energy_silence_samples = 0;
    }
    if (vad_end_pending_ && vad_end_samples_ >= kXzMusicTrailingSilenceSamples) {
        vad_end_pending_ = false;
        vad_started_ = false;
        if (vad_end_speech_ >= kXzMusicMinSpeechSamples) {
            ESP_LOGI(TAG, "VAD speaking end: stop listening speech=%u pcm=%u",
                     static_cast<unsigned>(vad_end_speech_),
                     static_cast<unsigned>(wav_body_.size() - 44u));
            capturing_ = false;
            Application::GetInstance().StopListening();
        } else {
            ESP_LOGI(TAG, "VAD short ignore speech=%u", static_cast<unsigned>(vad_end_speech_));
            wav_body_.clear();
            for (uint32_t i = 0; i < 44u; ++i) wav_body_.push_back(0);
            preroll_.clear();
            speech_samples_ = 0;
            vad_end_speech_ = 0;
            vad_end_samples_ = 0;
        }
    }
    return true;
}

bool XzMusicProtocol::SendText(const std::string& text) {
    ESP_LOGI(TAG, "SendText: %s", text.c_str());
    if (text.find("listen") != std::string::npos) {
        if (text.find("\"state\":\"start\"") != std::string::npos ||
            text.find("\"state\":\"detect\"") != std::string::npos) {
            capturing_ = true;
            wav_body_.clear();
            for (uint32_t i = 0; i < 44u; ++i) wav_body_.push_back(0);
            preroll_.clear();
            vad_started_ = false;
            vad_end_pending_ = false;
            vad_end_speech_ = 0;
            vad_end_samples_ = 0;
            speech_samples_ = 0;
            silence_samples_ = 0;
            xz_music_agc_reset();
            ws_voice_active_ = ws_connected_ && SendWsText("{\"type\":\"voice_start\"}");
            OpenAudioChannel();
        } else if (text.find("\"state\":\"stop\"") != std::string::npos ||
                   text.find("\"type\":\"abort\"") != std::string::npos) {
            capturing_ = false;
            vad_started_ = false;
            vad_end_pending_ = false;
            speech_samples_ = 0;
            preroll_.clear();
            if (ws_voice_active_) {
                const bool abort = text.find("\"type\":\"abort\"") != std::string::npos;
                SendWsText(abort ? "{\"type\":\"voice_cancel\"}" : "{\"type\":\"voice_end\"}");
                ws_voice_active_ = false;
                wav_body_.clear();
            } else if (wav_body_.size() > 44u) {
                UploadVoice();
            } else {
                wav_body_.clear();
            }
        }
    }
    return true;
}

bool XzMusicProtocol::UploadVoice() {
    if (wav_body_.size() <= 44u) {
        wav_body_.clear();
        ESP_LOGW(TAG, "UploadVoice skipped: empty");
        return false;
    }
    if (token_.empty()) {
        SetError("xz_music token missing in NVS");
        wav_body_.clear();
        return false;
    }
    std::string ulaw = std::move(wav_body_);
    wav_body_.clear();
    size_t samples = ulaw.size() - 44u;
    if (samples > kXzMusicMaxUploadSamples) samples = kXzMusicMaxUploadSamples;
    // Decode captured u-law to PCM16 and let ASR see the full-quality waveform.
    std::string wav;
    for (uint32_t i = 0; i < 44u; ++i) wav.push_back(0);
    for (size_t i = 0; i < samples; ++i) {
        const int16_t s = xz_music_ulaw_decode(static_cast<uint8_t>(ulaw[44u + i]));
        wav.push_back(static_cast<char>(s & 0xff));
        wav.push_back(static_cast<char>((s >> 8) & 0xff));
    }
    const size_t data_len = samples * 2u;
    ESP_LOGI(TAG, "UploadVoice: %u samples (pcm16, %u bytes) agc_q10=%d clipped=%u peak=%d",
             static_cast<unsigned>(samples), static_cast<unsigned>(data_len),
             static_cast<int>(g_xz_music_agc_gain_q10),
             static_cast<unsigned>(g_xz_music_agc_clipped),
             static_cast<int>(g_xz_music_agc_peak));
    uint8_t* p = reinterpret_cast<uint8_t*>(wav.data());
    auto w16 = [p](size_t off, uint16_t v) {
        p[off] = (uint8_t)(v & 0xffu);
        p[off + 1] = (uint8_t)((v >> 8) & 0xffu);
    };
    auto w32 = [p](size_t off, uint32_t v) {
        p[off] = (uint8_t)(v & 0xffu);
        p[off + 1] = (uint8_t)((v >> 8) & 0xffu);
        p[off + 2] = (uint8_t)((v >> 16) & 0xffu);
        p[off + 3] = (uint8_t)((v >> 24) & 0xffu);
    };
    std::memcpy(p, "RIFF", 4);
    w32(4, 36u + data_len);
    std::memcpy(p + 8, "WAVEfmt ", 8);
    w32(16, 16);
    w16(20, 1);        // PCM16
    w16(22, 1);        // mono
    w32(24, 16000);    // sample rate
    w32(28, 32000);    // bytes/sec
    w16(32, 2);        // block align
    w16(34, 16);       // bits per sample
    std::memcpy(p + 36, "data", 4);
    w32(40, data_len);

    auto network = Board::GetInstance().GetNetwork();
    if (!network) {
        SetError("xz_music network unavailable");
        return false;
    }
    auto http = network->CreateHttp(0);
    http->SetTimeout(8000);
    http->SetHeader("Authorization", "Bearer " + token_);
    http->SetHeader("X-Device-Id", device_id_);
    http->SetHeader("Content-Type", "audio/wav");
    http->SetHeader("Accept", "application/json");
    http->SetContent(std::move(wav));
    const std::string url = server_url_ + "/api/device/voice";
    if (auto opened = http->Open("POST", url); !opened) {
        SetError("xz_music voice HTTP open failed", opened.error().ToString());
        return false;
    }
    auto status = http->GetStatusCode();
    if (!status) {
        SetError("xz_music voice status read failed", status.error().ToString());
        return false;
    }
    std::string body = http->ReadAll();
    http->Close();
    ESP_LOGI(TAG, "voice HTTP status=%d body=%s", *status, body.c_str());
    if (*status != 200) {
        ESP_LOGE(TAG, "Voice upload failed: %d %s", *status, body.c_str());
        SetError("xz_music voice upload failed");
        return false;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    if (!root) {
        SetError("xz_music voice response JSON invalid");
        return false;
    }
    ApplyResponseJson(root);
    cJSON_Delete(root);
    return true;
}

void XzMusicProtocol::ApplyResponseJson(const cJSON* root) {
    auto pstate = cJSON_GetObjectItem(root, "state");
    if (pstate && cJSON_IsObject(pstate)) {
        auto sv = cJSON_GetObjectItem(pstate, "volume");
        if (cJSON_IsNumber(sv)) {
            int vol = sv->valueint;
            if (vol < 0) vol = 0;
            if (vol > 100) vol = 100;
            last_volume_ = vol;
            Board::GetInstance().GetAudioCodec()->SetOutputVolume(vol);
        }
    }
    auto reply_url = cJSON_GetObjectItem(root, "reply_url");
    bool reply_played = false;
    auto reply_has_url = [&]() {
        return !reply_played && reply_url && cJSON_IsString(reply_url) &&
               reply_url->valuestring[0];
    };
    auto play_reply_if_any = [&]() {
        if (reply_has_url()) {
            PlayWavUrl(std::string(reply_url->valuestring));
            reply_played = true;
        }
    };
    auto command = cJSON_GetObjectItem(root, "player_command");
    if (command && cJSON_IsObject(command)) {
        auto kind = cJSON_GetObjectItem(command, "type");
        if (kind && cJSON_IsString(kind)) {
            const std::string k(kind->valuestring);
            auto& app = Application::GetInstance();
            if (k == "play") {
                auto cmd_url = cJSON_GetObjectItem(command, "url");
                auto track = cJSON_GetObjectItem(command, "track_id");
                if (cmd_url && cJSON_IsString(cmd_url) && cmd_url->valuestring[0]) {
                    std::string url(xz_music_media_url(server_url_, std::string(cmd_url->valuestring)));
                    std::string title;
                    if (track && cJSON_IsString(track)) {
                        title = std::string(track->valuestring);
                    }
                    play_reply_if_any();
                    if (!PlayFromCatalog(title, url)) {
                        app.PlayMusicNow(std::move(url), std::move(title));
                    }
                }
            } else if (k == "pause") {
                app.PauseMusic();
            } else if (k == "resume") {
                auto cmd_url = cJSON_GetObjectItem(command, "url");
                auto track = cJSON_GetObjectItem(command, "track_id");
                if (cmd_url && cJSON_IsString(cmd_url) && cmd_url->valuestring[0]) {
                    std::string url(xz_music_media_url(server_url_, std::string(cmd_url->valuestring)));
                    std::string title;
                    if (track && cJSON_IsString(track)) title = std::string(track->valuestring);
                    play_reply_if_any();
                    if (!PlayFromCatalog(title, url)) {
                        app.PlayMusicNow(std::move(url), std::move(title));
                    }
                } else {
                    app.ResumeMusic();
                }
            } else if (k == "stop" || k == "shutdown") {
                app.StopMusic();
                if (k == "shutdown") ESP_LOGI(TAG, "xz_music shutdown: music stopped");
            } else if (k == "next") {
                app.NextMusic();
            } else if (k == "previous") {
                app.PrevMusic();
            } else if (k == "volume") {
                auto v = cJSON_GetObjectItem(command, "value");
                if (cJSON_IsNumber(v)) {
                    int vol = v->valueint;
                    if (vol < 0) vol = 0;
                    if (vol > 100) vol = 100;
                    last_volume_ = vol;
                    Board::GetInstance().GetAudioCodec()->SetOutputVolume(vol);
                    ESP_LOGI(TAG, "xz_music set volume=%d", vol);
                }
            } else {
                ESP_LOGI(TAG, "xz_music player command: %s", k.c_str());
            }
        }
    }
    play_reply_if_any();
    auto reply_text = cJSON_GetObjectItem(root, "reply_text");
    if (reply_text && cJSON_IsString(reply_text)) {
        ESP_LOGI(TAG, "xz_music reply: %s", reply_text->valuestring);
    }
}

void XzMusicProtocol::PlayWavUrl(const std::string& raw_url) {
    ESP_LOGI(TAG, "PlayWavUrl stream: %s", raw_url.c_str());
    if (!pcm_playback_callback_) return;
    std::string url = xz_music_media_url(server_url_, raw_url);
    auto network = Board::GetInstance().GetNetwork();
    if (!network) return;
    auto http = network->CreateHttp(0);
    http->SetTimeout(8000);
    http->SetHeader("X-Device-Id", device_id_);
    if (!token_.empty()) http->SetHeader("Authorization", "Bearer " + token_);
    if (auto opened = http->Open("GET", url); !opened) {
        ESP_LOGE(TAG, "WAV open failed: %s", url.c_str());
        return;
    }
    auto status = http->GetStatusCode();
    if (!status || *status != 200) {
        ESP_LOGE(TAG, "WAV status failed: %d", status ? *status : 0);
        http->Close();
        return;
    }
    constexpr size_t kMaxTtsBytes = 320 * 1024;
    auto parse_header = [](const uint8_t* data, size_t len, uint16_t& channels,
                           uint32_t& rate, size_t& data_off) -> bool {
        if (len < 12 || std::memcmp(data, "RIFF", 4) != 0 ||
            std::memcmp(data + 8, "WAVE", 4) != 0) {
            return false;
        }
        size_t off = 12;
        while (off + 8 <= len) {
            const uint32_t clen = (uint32_t)data[off + 4] | ((uint32_t)data[off + 5] << 8) |
                                  ((uint32_t)data[off + 6] << 16) |
                                  ((uint32_t)data[off + 7] << 24);
            if (std::memcmp(data + off, "fmt ", 4) == 0 && clen >= 16 && off + 24 <= len) {
                channels = (uint16_t)data[off + 10] | ((uint16_t)data[off + 11] << 8);
                rate = (uint32_t)data[off + 12] | ((uint32_t)data[off + 13] << 8) |
                       ((uint32_t)data[off + 14] << 16) | ((uint32_t)data[off + 15] << 24);
            } else if (std::memcmp(data + off, "data", 4) == 0) {
                data_off = off + 8;
                return rate > 0 && channels > 0;
            }
            off += 8 + ((clen + 1) & ~1u);
        }
        return false;
    };
    std::vector<uint8_t> header;
    header.reserve(1024);
    uint16_t channels = 0;
    uint32_t rate = 0;
    size_t data_off = 0;
    bool header_ok = false;
    while (header.size() < 4096) {
        uint8_t tmp[512];
        auto r = http->Read(reinterpret_cast<char*>(tmp), sizeof(tmp));
        if (!r) {
            ESP_LOGE(TAG, "WAV read failed: %s", r.error().ToString().c_str());
            http->Close();
            return;
        }
        if (*r == 0) break;
        header.insert(header.end(), tmp, tmp + *r);
        if (parse_header(header.data(), header.size(), channels, rate, data_off)) {
            header_ok = true;
            break;
        }
    }
    if (!header_ok || data_off >= header.size() || channels == 0 || rate == 0) {
        ESP_LOGE(TAG, "TTS bad WAV header");
        http->Close();
        return;
    }
    const size_t frame_bytes = 2u * channels;
    std::vector<uint8_t> pcm_buf;
    std::vector<int16_t> out_chunk;
    out_chunk.reserve(480);
    uint32_t phase = 0;
    size_t total = header.size();
    auto push_chunk = [&]() {
        if (!out_chunk.empty()) {
            pcm_playback_callback_(std::move(out_chunk));
            out_chunk.clear();
        }
    };
    auto consume = [&](const uint8_t* data, size_t len) {
        pcm_buf.insert(pcm_buf.end(), data, data + len);
        const size_t frames = pcm_buf.size() / frame_bytes;
        for (size_t i = 0; i < frames; ++i) {
            const uint8_t* p = pcm_buf.data() + i * frame_bytes;
            const int16_t v = (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
            phase += 24000u;
            while (phase >= rate) {
                phase -= rate;
                out_chunk.push_back(v);
                if (out_chunk.size() >= 480u) push_chunk();
            }
        }
        if (frames > 0) {
            pcm_buf.erase(pcm_buf.begin(), pcm_buf.begin() + frames * frame_bytes);
        }
    };
    consume(header.data() + data_off, header.size() - data_off);
    while (total < kMaxTtsBytes) {
        uint8_t buf[2048];
        const size_t want = std::min(sizeof(buf), kMaxTtsBytes - total);
        auto r = http->Read(reinterpret_cast<char*>(buf), want);
        if (!r) {
            ESP_LOGE(TAG, "WAV read failed: %s", r.error().ToString().c_str());
            break;
        }
        if (*r == 0) break;
        total += static_cast<size_t>(*r);
        consume(buf, static_cast<size_t>(*r));
    }
    push_chunk();
    http->Close();
    ESP_LOGI(TAG, "TTS streamed %u bytes rate=%u ch=%u",
             static_cast<unsigned>(total), static_cast<unsigned>(rate),
             static_cast<unsigned>(channels));
}

void XzMusicProtocol::PlayLocalWav(const uint8_t* bytes, size_t len) {
    if (!bytes || len < 44 || std::memcmp(bytes, "RIFF", 4) != 0 ||
        std::memcmp(bytes + 8, "WAVE", 4) != 0 || !pcm_playback_callback_) {
        return;
    }
    uint16_t channels = 1;
    uint32_t rate = 16000;
    size_t data_off = 0;
    size_t data_len = 0;
    size_t off = 12;
    while (off + 8 <= len) {
        const uint32_t clen = (uint32_t)bytes[off + 4] | ((uint32_t)bytes[off + 5] << 8) |
                              ((uint32_t)bytes[off + 6] << 16) | ((uint32_t)bytes[off + 7] << 24);
        if (std::memcmp(bytes + off, "fmt ", 4) == 0 && clen >= 16) {
            channels = (uint16_t)bytes[off + 10] | ((uint16_t)bytes[off + 11] << 8);
            rate = (uint32_t)bytes[off + 12] | ((uint32_t)bytes[off + 13] << 8) |
                   ((uint32_t)bytes[off + 14] << 16) | ((uint32_t)bytes[off + 15] << 24);
        } else if (std::memcmp(bytes + off, "data", 4) == 0) {
            data_off = off + 8;
            data_len = clen;
            if (data_off + data_len > len) data_len = len - data_off;
            break;
        }
        off += 8 + ((clen + 1) & ~1u);
    }
    if (!data_off || !data_len || !rate || !channels) return;
    const size_t frames = data_len / (2u * channels);
    std::vector<int16_t> chunk;
    chunk.reserve(480);
    uint32_t phase = 0;
    for (size_t i = 0; i < frames; ++i) {
        const size_t p = data_off + i * 2u * channels;
        const int16_t v = (int16_t)((uint16_t)bytes[p] | ((uint16_t)bytes[p + 1] << 8));
        phase += 24000u;
        while (phase >= rate) {
            phase -= rate;
            chunk.push_back(v);
            if (chunk.size() >= 480u) {
                pcm_playback_callback_(std::move(chunk));
                chunk.clear();
            }
        }
    }
    if (!chunk.empty()) pcm_playback_callback_(std::move(chunk));
}

void XzMusicProtocol::PromptOtaUnreachable() {
    if (ota_unreachable_prompted_) return;
    ota_unreachable_prompted_ = true;
    ESP_LOGW(TAG, "OTA address unreachable, play local prompt");
    PlayLocalWav(kXzMusicOtaErrorWav, kXzMusicOtaErrorWavSize);
}

void XzMusicProtocol::PlayWavBytes(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < 44 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        ESP_LOGE(TAG, "TTS is not RIFF/WAVE");
        return;
    }
    uint16_t channels = 1;
    uint32_t rate = 16000;
    size_t data_off = 0;
    size_t data_len = 0;
    size_t off = 12;
    while (off + 8 <= bytes.size()) {
        uint32_t len = (uint32_t)bytes[off + 4] | ((uint32_t)bytes[off + 5] << 8) |
                       ((uint32_t)bytes[off + 6] << 16) | ((uint32_t)bytes[off + 7] << 24);
        if (std::memcmp(bytes.data() + off, "fmt ", 4) == 0 && len >= 16) {
            channels = (uint16_t)bytes[off + 10] | ((uint16_t)bytes[off + 11] << 8);
            rate = (uint32_t)bytes[off + 12] | ((uint32_t)bytes[off + 13] << 8) |
                   ((uint32_t)bytes[off + 14] << 16) | ((uint32_t)bytes[off + 15] << 24);
        } else if (std::memcmp(bytes.data() + off, "data", 4) == 0) {
            data_off = off + 8;
            data_len = len;
            if (data_off + data_len > bytes.size()) {
                data_len = bytes.size() - data_off;
            }
            break;
        }
        off += 8 + ((len + 1) & ~1u);
    }
    if (!data_off || !data_len || !rate || !channels) {
        return;
    }
    const size_t frames = data_len / (2u * channels);
    const uint32_t out_rate = 24000;
    const size_t out_frames = (frames * out_rate + rate - 1) / rate;
    std::vector<int16_t> pcm;
    pcm.resize(out_frames);
    for (size_t i = 0; i < out_frames; ++i) {
        const uint32_t src = (uint32_t)((uint64_t)i * rate / out_rate);
        if (src >= frames) {
            pcm[i] = 0;
            continue;
        }
        const size_t p = data_off + src * 2u * channels;
        pcm[i] = (int16_t)((uint16_t)bytes[p] | ((uint16_t)bytes[p + 1] << 8));
    }
    if (!pcm_playback_callback_) {
        return;
    }
    const size_t chunk = 480;
    for (size_t i = 0; i < pcm.size(); i += chunk) {
        const size_t n = (i + chunk <= pcm.size()) ? chunk : (pcm.size() - i);
        std::vector<int16_t> part;
        part.resize(n);
        for (size_t j = 0; j < n; ++j) {
            part[j] = pcm[i + j];
        }
        pcm_playback_callback_(std::move(part));
    }
}

void XzMusicProtocol::OnPlaybackProgress(uint32_t playback_id, uint32_t position_ms) {
    (void)playback_id;
    if (token_.empty()) {
        return;
    }
    const uint32_t now_s = esp_timer_get_time() / 1000000u;
    if (now_s < last_progress_seconds_ + 5u) {
        return;
    }
    last_progress_seconds_ = now_s;
    auto& app = Application::GetInstance();
    if (!app.IsMusicBusy()) {
        return;
    }
    ESP_LOGI(TAG, "progress pos=%lu ms", static_cast<unsigned long>(position_ms));
    const uint32_t duration_ms = (uint32_t)app.MusicDurationSeconds() * 1000u;
    std::string battery_suffix;
    if (now_s >= last_progress_battery_seconds_ + 60u) {
        int level = 0;
        bool charging = false;
        bool discharging = false;
        if (Board::GetInstance().GetBatteryLevel(level, charging, discharging)) {
            last_progress_battery_seconds_ = now_s;
            char battery_json[64];
            snprintf(battery_json, sizeof(battery_json),
                     ",\"battery_level\":%d,\"battery_charging\":%s",
                     level, charging ? "true" : "false");
            battery_suffix = battery_json;
        }
    }
    std::string track_id;
    {
        const std::string& current_url = app.GetCurrentMusicUrl();
        const size_t pos = current_url.find("/media/");
        if (pos != std::string::npos) {
            track_id = current_url.substr(pos + 7u);
        }
    }
    app.Schedule([this, position_ms, duration_ms, track_id, battery_suffix]() {
        auto network = Board::GetInstance().GetNetwork();
        if (!network) {
            return;
        }
        auto http = network->CreateHttp(0);
        http->SetHeader("Authorization", "Bearer " + token_);
        http->SetHeader("X-Device-Id", device_id_);
        http->SetHeader("Content-Type", "application/json");
        char buf[256];
        if (!track_id.empty()) {
            snprintf(buf, sizeof(buf),
                     "{\"position_ms\":%lu,\"duration_ms\":%lu,\"track_id\":\"%s\"%s}",
                     static_cast<unsigned long>(position_ms),
                     static_cast<unsigned long>(duration_ms),
                     track_id.c_str(),
                     battery_suffix.c_str());
        } else {
            snprintf(buf, sizeof(buf),
                     "{\"position_ms\":%lu,\"duration_ms\":%lu%s}",
                     static_cast<unsigned long>(position_ms),
                     static_cast<unsigned long>(duration_ms),
                     battery_suffix.c_str());
        }
        http->SetContent(std::string(buf));
        if (ws_connected_) {
            std::string payload(buf);
            if (!payload.empty() && payload[0] == '{') {
                std::string ws_message = "{\"type\":\"progress\"," + payload.substr(1);
                if (SendWsText(ws_message)) {
                    return;
                }
            }
        }
        if (auto opened = http->Open("POST", server_url_ + "/api/device/player/progress"); opened) {
            auto status = http->GetStatusCode();
            if (status && *status == 200) {
                std::string body = http->ReadAll();
                cJSON* root = cJSON_Parse(body.c_str());
                if (root) {
                    auto reply_url = cJSON_GetObjectItem(root, "reply_url");
                    if (reply_url && cJSON_IsString(reply_url) &&
                        reply_url->valuestring[0] != '\0') {
                        ESP_LOGI(TAG, "progress low battery reminder: %s",
                                 reply_url->valuestring);
                        PlayWavUrl(std::string(reply_url->valuestring));
                    }
                    cJSON_Delete(root);
                }
            }
            http->Close();
        }
    });
}

void XzMusicProtocol::OnVadStateChange(bool speaking) {
    if (!capturing_) {
        return;
    }
    if (speaking) {
        vad_end_pending_ = false;
        vad_end_samples_ = 0;
        if (!vad_started_) {
            // Append the newest pre-roll bytes (already encoded) and then
            // continue appending every incoming sample with no drops.
            if (preroll_.size() > 0) {
                for (size_t i = 0; i < preroll_.size(); ++i) {
                    wav_body_.push_back(static_cast<char>(preroll_[i]));
                }
                preroll_.clear();
            }
            if (wav_body_.size() < 44u) {
                wav_body_.clear();
                for (uint32_t i = 0; i < 44u; ++i) wav_body_.push_back(0);
            }
            vad_started_ = true;
            speech_samples_ = 0;
            ESP_LOGI(TAG, "VAD speaking start");
        }
    } else if (vad_started_ && !vad_end_pending_) {
        vad_end_pending_ = true;
        vad_end_speech_ = speech_samples_;
        vad_end_samples_ = 0;
        ESP_LOGI(TAG, "VAD speaking end pending: speech=%u pcm=%u",
                 static_cast<unsigned>(vad_end_speech_),
                 static_cast<unsigned>(wav_body_.size() - 44u));
    }
}

bool XzMusicProtocol::CheckFirmware(std::string& url, std::string& version) {
    auto network = Board::GetInstance().GetNetwork();
    if (!network || token_.empty()) return false;
    auto http = network->CreateHttp(0);
    http->SetTimeout(8000);
    http->SetHeader("Authorization", "Bearer " + token_);
    http->SetHeader("X-Device-Id", device_id_);
    http->SetHeader("Accept", "application/json");
    const std::string current = xz_music_current_firmware_version();
    if (!current.empty()) {
        http->SetHeader("X-Current-Version", current.c_str());
    }
    const std::string info_url = server_url_ + "/api/device/firmware/info";
    if (auto opened = http->Open("GET", info_url); !opened) {
        ESP_LOGW(TAG, "OTA info open failed: %s", opened.error().ToString().c_str());
        return false;
    }
    auto status = http->GetStatusCode();
    if (!status || *status != 200) {
        if (status) ESP_LOGW(TAG, "OTA info status=%d", *status);
        http->Close();
        return false;
    }
    std::string body = http->ReadAll();
    http->Close();
    cJSON* root = cJSON_Parse(body.c_str());
    if (!root) return false;
    auto aval = cJSON_GetObjectItem(root, "available");
    auto ver = cJSON_GetObjectItem(root, "version");
    if (!aval || !cJSON_IsBool(aval) || !cJSON_IsTrue(aval)) {
        cJSON_Delete(root);
        return false;
    }
    if (!ver || !cJSON_IsString(ver) || !ver->valuestring[0]) {
        cJSON_Delete(root);
        return false;
    }
    const std::string new_version(ver->valuestring);
    cJSON_Delete(root);
    if (new_version == current) return false;
    ESP_LOGI(TAG, "OTA firmware available: current=%s new=%s", current.c_str(), new_version.c_str());
    url = server_url_ + "/api/device/firmware";
    version = new_version;
    return true;
}

bool XzMusicProtocol::SyncTimeOnline() {
    if (server_url_.empty()) {
        PromptOtaUnreachable();
        return false;
    }
    auto network = Board::GetInstance().GetNetwork();
    if (!network || token_.empty()) return false;
    auto http = network->CreateHttp(0);
    http->SetTimeout(8000);
    http->SetHeader("Authorization", "Bearer " + token_);
    http->SetHeader("X-Device-Id", device_id_);
    http->SetHeader("Content-Type", "application/json");
    http->SetContent(std::string("{}"));
    if (auto opened = http->Open("POST", server_url_ + "/api/device/online"); !opened) {
        ESP_LOGE(TAG, "online open failed: %s", opened.error().ToString().c_str());
        PromptOtaUnreachable();
        return false;
    }
    auto status = http->GetStatusCode();
    if (!status || *status != 200) {
        ESP_LOGE(TAG, "online status failed: %d", status ? *status : 0);
        http->Close();
        return false;
    }
    std::string body = http->ReadAll();
    http->Close();
    cJSON* root = cJSON_Parse(body.c_str());
    if (!root) return false;
    auto ts = cJSON_GetObjectItem(root, "timestamp_ms");
    bool ok = false;
    if (cJSON_IsNumber(ts)) {
        const double ts_ms = ts->valuedouble;
        struct timeval tv;
        tv.tv_sec = (time_t)(ts_ms / 1000.0);
        tv.tv_usec = (suseconds_t)((long long)ts_ms % 1000) * 1000;
        settimeofday(&tv, NULL);
        ok = true;
        ESP_LOGI(TAG, "time synced via online timestamp=%.0f", ts_ms);
    }
    cJSON_Delete(root);
    ReportBattery();
    return ok;
}

void XzMusicProtocol::ReportBattery() {
    if (token_.empty()) return;
    int level = 0;
    bool charging = false;
    bool discharging = false;
    auto& board = Board::GetInstance();
    if (!board.GetBatteryLevel(level, charging, discharging)) return;
    if (ws_connected_) {
        char ws_body[128];
        snprintf(ws_body, sizeof(ws_body),
                 "{\"type\":\"battery\",\"level\":%d,\"charging\":%s}",
                 level, charging ? "true" : "false");
        if (SendWsText(ws_body)) {
            ESP_LOGI(TAG, "battery reported via ws level=%d charging=%d",
                     level, charging ? 1 : 0);
            return;
        }
    }
    auto network = board.GetNetwork();
    if (!network) return;
    auto http = network->CreateHttp(0);
    http->SetTimeout(3000);
    http->SetHeader("Authorization", "Bearer " + token_);
    http->SetHeader("X-Device-Id", device_id_);
    http->SetHeader("Content-Type", "application/json");
    char body[96];
    snprintf(body, sizeof(body), "{\"level\":%d,\"charging\":%s}", level, charging ? "true" : "false");
    http->SetContent(std::string(body));
    if (auto opened = http->Open("POST", server_url_ + "/api/device/battery"); opened) {
        auto status = http->GetStatusCode();
        std::string response;
        if (status && *status == 200) {
            response = http->ReadAll();
            ESP_LOGI(TAG, "battery reported level=%d charging=%d", level, charging ? 1 : 0);
        }
        http->Close();
        if (!response.empty()) {
            cJSON* root = cJSON_Parse(response.c_str());
            if (root) {
                auto reply_url = cJSON_GetObjectItem(root, "reply_url");
                if (reply_url && cJSON_IsString(reply_url) && reply_url->valuestring[0]) {
                    ESP_LOGI(TAG, "battery low voice reminder: %s", reply_url->valuestring);
                    PlayWavUrl(std::string(reply_url->valuestring));
                }
                cJSON_Delete(root);
            }
        }
    }
}

void XzMusicProtocol::SendOffline() {
    if (token_.empty()) return;
    auto network = Board::GetInstance().GetNetwork();
    if (!network) return;
    auto http = network->CreateHttp(0);
    http->SetTimeout(3000);
    http->SetHeader("Authorization", "Bearer " + token_);
    http->SetHeader("X-Device-Id", device_id_);
    http->SetHeader("Content-Type", "application/json");
    http->SetContent(std::string("{}"));
    if (auto opened = http->Open("POST", server_url_ + "/api/device/offline"); opened) {
        auto status = http->GetStatusCode();
        if (status && *status == 200) http->ReadAll();
        http->Close();
    }
    ESP_LOGI(TAG, "offline reported");
}

bool XzMusicProtocol::PlayFromCatalog(const std::string& track_id, const std::string& fallback_url) {
    (void)fallback_url;
    if (token_.empty()) return false;
    auto network = Board::GetInstance().GetNetwork();
    if (!network) return false;
    auto http = network->CreateHttp(0);
    http->SetTimeout(5000);
    http->SetHeader("Authorization", "Bearer " + token_);
    http->SetHeader("X-Device-Id", device_id_);
    if (auto opened = http->Open("GET", server_url_ + "/api/device/catalog"); !opened) return false;
    auto status = http->GetStatusCode();
    if (!status || *status != 200) { http->Close(); return false; }
    std::string body = http->ReadAll();
    http->Close();
    cJSON* root = cJSON_Parse(body.c_str());
    if (!root) return false;
    auto tracks = cJSON_GetObjectItem(root, "tracks");
    if (!tracks || !cJSON_IsArray(tracks)) { cJSON_Delete(root); return false; }
    std::string urls, titles;
    int selected = 0;
    int idx = 0;
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, tracks) {
        auto u = cJSON_GetObjectItem(item, "url");
        auto t = cJSON_GetObjectItem(item, "title");
        auto a = cJSON_GetObjectItem(item, "artist");
        auto id = cJSON_GetObjectItem(item, "id");
        if (!u || !cJSON_IsString(u) || !u->valuestring[0]) continue;
        std::string url = xz_music_media_url(server_url_, std::string(u->valuestring));
        std::string title;
        if (a && cJSON_IsString(a) && a->valuestring[0]) title = std::string(a->valuestring) + " - ";
        if (t && cJSON_IsString(t)) title += std::string(t->valuestring);
        if (idx > 0) { urls += "\n"; titles += "\n"; }
        urls += url;
        titles += title;
        if (!track_id.empty() && id && cJSON_IsString(id) &&
            std::string(id->valuestring) == track_id) selected = idx;
        idx++;
    }
    cJSON_Delete(root);
    if (idx == 0) return false;
    Application::GetInstance().SetMusicQueue(urls, titles, selected);
    ESP_LOGI(TAG, "catalog queue loaded: %d tracks, selected=%d", idx, selected);
    return true;
}
