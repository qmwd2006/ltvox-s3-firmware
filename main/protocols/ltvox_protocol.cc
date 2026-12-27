#include "ltvox_protocol.h"

#include "board.h"
#include "application.h"
#include "settings.h"
#include "system_info.h"
#include <http.h>
#include <cJSON.h>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <cstring>

#define TAG "LtvoxProtocol"

#if !defined(CONFIG_LTVOX_MEDIA_URL)
#define CONFIG_LTVOX_MEDIA_URL "http://192.168.31.178:8080"
#endif
static std::string ltvox_media_url(const std::string& raw) {
    if (!raw.empty() && raw[0] == '/') {
        return std::string(CONFIG_LTVOX_MEDIA_URL) + raw;
    }
    return raw;
}

#if !defined(CONFIG_LTVOX_SERVER_URL)
#define CONFIG_LTVOX_SERVER_URL "http://192.168.31.178:8080"
#endif
#if !defined(CONFIG_LTVOX_DEVICE_ID)
#define CONFIG_LTVOX_DEVICE_ID "waveshare-s3-audio-01"
#endif
#if !defined(CONFIG_LTVOX_DEFAULT_DEVICE_TOKEN)
#define CONFIG_LTVOX_DEFAULT_DEVICE_TOKEN "ltvox-public-default-device-token"
#endif

static std::string ltvox_mac_device_id() {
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
    return std::string(CONFIG_LTVOX_DEVICE_ID);
}

LtvoxProtocol::LtvoxProtocol() {
    server_url_ = CONFIG_LTVOX_SERVER_URL;
    Settings settings("ltvox", false);
    token_ = settings.GetString("device_token");
    if (token_.empty()) {
        token_ = CONFIG_LTVOX_DEFAULT_DEVICE_TOKEN;
    }
    device_id_ = settings.GetString("device_id");
    if (device_id_.empty()) {
        device_id_ = ltvox_mac_device_id();
    }
    session_id_ = device_id_;
    server_sample_rate_ = 16000;
    server_frame_duration_ = 60;
}

bool LtvoxProtocol::Start() {
    if (on_connected_) {
        on_connected_();
    }
    ESP_LOGI(TAG, "Ltvox protocol started, device_id=%s token=%s", device_id_.c_str(),
             token_.empty() ? "missing" : "set");
    Application::GetInstance().Schedule([this]() { SyncTimeOnline(); });
    return true;
}

bool LtvoxProtocol::OpenAudioChannel() {
    channel_open_ = true;
    if (on_audio_channel_opened_) {
        on_audio_channel_opened_();
    }
    return true;
}

void LtvoxProtocol::CloseAudioChannel(bool send_goodbye) {
    if (channel_open_ && send_goodbye) {
        SendText("{\"type\":\"listen\",\"state\":\"stop\"}");
    }
    channel_open_ = false;
    if (on_audio_channel_closed_) {
        on_audio_channel_closed_();
    }
}

bool LtvoxProtocol::SendAudio(std::unique_ptr<AudioStreamPacket> packe) {
    if (!packe) return false;
    if (!capturing_ || packe->pcm.empty()) return true;
    for (size_t i = 0; i < packe->pcm.size(); ++i) {
        pcm_.push_back(packe->pcm[i]);
    }
    if (vad_started_) speech_samples_ += packe->pcm.size();
    constexpr size_t kMaxUploadSamples = 16000u;
    if (!vad_started_ && pcm_.size() > kMaxUploadSamples) {
        const size_t drop = pcm_.size() - kMaxUploadSamples / 2u;
        pcm_.erase(pcm_.begin(), pcm_.begin() + drop);
    } else if (vad_started_ && pcm_.size() >= kMaxUploadSamples) {
        vad_started_ = false;
        ESP_LOGI(TAG, "VAD max: stop listening samples=%u",
                 static_cast<unsigned>(pcm_.size()));
        Application::GetInstance().StopListening();
    }
    return true;
}

bool LtvoxProtocol::SendText(const std::string& text) {
    ESP_LOGI(TAG, "SendText: %s", text.c_str());
    if (text.find("listen") != std::string::npos) {
        if (text.find("\"state\":\"start\"") != std::string::npos ||
            text.find("\"state\":\"detect\"") != std::string::npos) {
            capturing_ = true;
            pcm_.clear();
            vad_started_ = false;
            speech_samples_ = 0;
            silence_samples_ = 0;
            OpenAudioChannel();
        } else if (text.find("\"state\":\"stop\"") != std::string::npos ||
                   text.find("\"type\":\"abort\"") != std::string::npos) {
            capturing_ = false;
            vad_started_ = false;
            speech_samples_ = 0;
            if (!pcm_.empty()) {
                UploadVoice();
            }
        }
    }
    return true;
}

bool LtvoxProtocol::UploadVoice() {
    if (pcm_.empty()) {
        ESP_LOGW(TAG, "UploadVoice skipped: empty pcm");
        return false;
    }
    ESP_LOGI(TAG, "UploadVoice: %u samples", static_cast<unsigned>(pcm_.size()));
    if (token_.empty()) {
        SetError("ltvox token missing in NVS");
        pcm_.clear();
        return false;
    }
    // Move the capture buffer out and free it before building the WAV string:
    // only ~100KB SRAM is free, so keeping pcm + wav + string simultaneously OOMs.
    std::vector<int16_t> pcm = std::move(pcm_);
    pcm_.clear();
    size_t samples = pcm.size();
    if (samples > 16000u) samples = 16000u;
    std::vector<uint8_t> wav;
    const size_t data_len = samples * 2u;
    wav.resize(44u + data_len);
    auto w16 = [&wav](size_t off, uint16_t v) {
        wav[off] = (uint8_t)(v & 0xffu);
        wav[off + 1] = (uint8_t)((v >> 8) & 0xffu);
    };
    auto w32 = [&wav](size_t off, uint32_t v) {
        wav[off] = (uint8_t)(v & 0xffu);
        wav[off + 1] = (uint8_t)((v >> 8) & 0xffu);
        wav[off + 2] = (uint8_t)((v >> 16) & 0xffu);
        wav[off + 3] = (uint8_t)((v >> 24) & 0xffu);
    };
    std::memcpy(wav.data(), "RIFF", 4);
    w32(4, 36u + data_len);
    std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
    w32(16, 16);
    w16(20, 1);
    w16(22, 1);
    w32(24, 16000);
    w32(28, 32000);
    w16(32, 2);
    w16(34, 16);
    std::memcpy(wav.data() + 36, "data", 4);
    w32(40, data_len);
    int32_t maxv = 0;
    for (size_t i = 0; i < samples; ++i) {
        const int32_t a = pcm[i] < 0 ? -pcm[i] : pcm[i];
        if (a > maxv) maxv = a;
    }
    uint32_t gain = 1;
    if (maxv > 50 && maxv < 6000) {
        gain = 6000u / static_cast<uint32_t>(maxv);
        if (gain > 8) gain = 8;
        if (gain < 1) gain = 1;
    }
    ESP_LOGI(TAG, "UploadVoice peak=%d gain=%u", static_cast<int>(maxv),
             static_cast<unsigned>(gain));
    for (size_t i = 0; i < samples; ++i) {
        int32_t v = static_cast<int32_t>(pcm[i]) * static_cast<int32_t>(gain);
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        const uint16_t u = (uint16_t)static_cast<int16_t>(v);
        wav[44 + i * 2] = (uint8_t)(u & 0xffu);
        wav[45 + i * 2] = (uint8_t)((u >> 8) & 0xffu);
    }
    {
        std::vector<int16_t> empty;
        pcm.swap(empty);
    }

    auto network = Board::GetInstance().GetNetwork();
    if (!network) {
        SetError("ltvox network unavailable");
        return false;
    }
    auto http = network->CreateHttp(0);
    http->SetTimeout(8000);
    http->SetHeader("Authorization", "Bearer " + token_);
    http->SetHeader("X-Device-Id", device_id_);
    http->SetHeader("Content-Type", "audio/wav");
    http->SetHeader("Accept", "application/json");
    http->SetContent(std::string(reinterpret_cast<const char*>(wav.data()), wav.size()));
    // Release the WAV source buffer before TLS open: SRAM is ~100KB and
    // http body + TLS handshake need the space.
    {
        std::vector<uint8_t> empty;
        wav.swap(empty);
    }
    const std::string url = server_url_ + "/api/device/voice";
    if (auto opened = http->Open("POST", url); !opened) {
        SetError("ltvox voice HTTP open failed", opened.error().ToString());
        return false;
    }
    auto status = http->GetStatusCode();
    if (!status) {
        SetError("ltvox voice status read failed", status.error().ToString());
        return false;
    }
    std::string body = http->ReadAll();
    http->Close();
    ESP_LOGI(TAG, "voice HTTP status=%d body=%s", *status, body.c_str());
    if (*status != 200) {
        ESP_LOGE(TAG, "Voice upload failed: %d %s", *status, body.c_str());
        SetError("ltvox voice upload failed");
        return false;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    if (!root) {
        SetError("ltvox voice response JSON invalid");
        return false;
    }
    // Server player state is the volume truth (web slider / voice volume).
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
    bool music_started = false;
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
                    std::string url(ltvox_media_url(std::string(cmd_url->valuestring)));
                    std::string title;
                    if (track && cJSON_IsString(track)) {
                        title = std::string(track->valuestring);
                    }
                    if (PlayFromCatalog(title, url)) {
                        music_started = true;
                    } else {
                        app.PlayMusicNow(std::move(url), std::move(title));
                        music_started = true;
                    }
                }
            } else if (k == "pause") {
                app.PauseMusic();
            } else if (k == "resume") {
                auto cmd_url = cJSON_GetObjectItem(command, "url");
                auto track = cJSON_GetObjectItem(command, "track_id");
                if (cmd_url && cJSON_IsString(cmd_url) && cmd_url->valuestring[0]) {
                    std::string url(ltvox_media_url(std::string(cmd_url->valuestring)));
                    std::string title;
                    if (track && cJSON_IsString(track)) title = std::string(track->valuestring);
                    if (PlayFromCatalog(title, url)) {
                        music_started = true;
                    } else {
                        app.PlayMusicNow(std::move(url), std::move(title));
                        music_started = true;
                    }
                } else {
                    app.ResumeMusic();
                }
            } else if (k == "stop" || k == "shutdown") {
                app.StopMusic();
                if (k == "shutdown") ESP_LOGI(TAG, "ltvox shutdown: music stopped");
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
                    ESP_LOGI(TAG, "ltvox set volume=%d", vol);
                }
            } else {
                ESP_LOGI(TAG, "ltvox player command: %s", k.c_str());
            }
        }
    }
    auto reply_url = cJSON_GetObjectItem(root, "reply_url");
    if (!music_started && reply_url && cJSON_IsString(reply_url) && reply_url->valuestring[0]) {
        PlayWavUrl(std::string(reply_url->valuestring));
    }
    auto reply_text = cJSON_GetObjectItem(root, "reply_text");
    if (reply_text && cJSON_IsString(reply_text)) {
        ESP_LOGI(TAG, "ltvox reply: %s", reply_text->valuestring);
    }
    cJSON_Delete(root);
    return true;
}

void LtvoxProtocol::PlayWavUrl(const std::string& raw_url) {
    ESP_LOGI(TAG, "PlayWavUrl buffer: %s", raw_url.c_str());
    std::string url = ltvox_media_url(raw_url);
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
    int body_len = static_cast<int>(http->GetBodyLength());
    if (body_len < 44) {
        ESP_LOGE(TAG, "WAV bad content length %d", body_len);
        http->Close();
        return;
    }
    const int kMaxTtsBytes = 320 * 1024;
    if (body_len > kMaxTtsBytes) body_len = kMaxTtsBytes;
    uint8_t* wav = static_cast<uint8_t*>(
        heap_caps_malloc(static_cast<size_t>(body_len), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!wav) {
        ESP_LOGE(TAG, "TTS PSRAM alloc failed %d", body_len);
        http->Close();
        return;
    }
    int got = 0;
    while (got < body_len) {
        auto r = http->Read(reinterpret_cast<char*>(wav) + got, body_len - got);
        if (!r) {
            ESP_LOGE(TAG, "TTS read failed at %d", got);
            break;
        }
        if (*r == 0) break;
        got += *r;
    }
    http->Close();
    if (got < 44 || std::memcmp(wav, "RIFF", 4) != 0 ||
        std::memcmp(wav + 8, "WAVE", 4) != 0) {
        ESP_LOGE(TAG, "TTS is not RIFF/WAVE (%d)", got);
        heap_caps_free(wav);
        return;
    }
    uint16_t channels = 1;
    uint32_t rate = 16000;
    size_t data_off = 0;
    size_t off = 12;
    while (off + 8 <= static_cast<size_t>(got)) {
        uint32_t len = (uint32_t)wav[off+4] | ((uint32_t)wav[off+5]<<8) |
                       ((uint32_t)wav[off+6]<<16) | ((uint32_t)wav[off+7]<<24);
        if (std::memcmp(wav + off, "fmt ", 4) == 0 && len >= 16) {
            channels = (uint16_t)wav[off+10] | ((uint16_t)wav[off+11]<<8);
            rate = (uint32_t)wav[off+12] | ((uint32_t)wav[off+13]<<8) |
                   ((uint32_t)wav[off+14]<<16) | ((uint32_t)wav[off+15]<<24);
        } else if (std::memcmp(wav + off, "data", 4) == 0) {
            data_off = off + 8;
            break;
        }
        off += 8 + ((len + 1) & ~1u);
    }
    if (!data_off || !rate || !channels || data_off >= static_cast<size_t>(got)) {
        ESP_LOGE(TAG, "TTS bad WAV header");
        heap_caps_free(wav);
        return;
    }
    const uint8_t* pcm = wav + data_off;
    const size_t frames = static_cast<size_t>(got - data_off) / (2u * channels);
    std::vector<int16_t> out_chunk;
    uint32_t phase = 0;
    auto push_chunk = [&]() {
        if (!out_chunk.empty() && pcm_playback_callback_) {
            pcm_playback_callback_(std::move(out_chunk));
        }
        out_chunk.clear();
    };
    for (size_t i = 0; i < frames; ++i) {
        const size_t p = i * 2u * channels;
        const int16_t v = (int16_t)((uint16_t)pcm[p] | ((uint16_t)pcm[p+1] << 8));
        phase += 24000u;
        while (phase >= rate) {
            phase -= rate;
            out_chunk.push_back(v);
            if (out_chunk.size() >= 480u) push_chunk();
        }
    }
    push_chunk();
    heap_caps_free(wav);
    ESP_LOGI(TAG, "TTS buffered and played %d bytes rate=%u ch=%u", got,
             static_cast<unsigned>(rate), static_cast<unsigned>(channels));
}

void LtvoxProtocol::PlayWavBytes(const std::vector<uint8_t>& bytes) {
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

void LtvoxProtocol::OnPlaybackProgress(uint32_t playback_id, uint32_t position_ms) {
    (void)playback_id;
    if (token_.empty()) {
        return;
    }
    const uint32_t now_s = esp_timer_get_time() / 1000000u;
    if (now_s < last_progress_seconds_ + 2u) {
        return;
    }
    last_progress_seconds_ = now_s;
    auto& app = Application::GetInstance();
    if (!app.IsMusicBusy()) {
        return;
    }
    ESP_LOGI(TAG, "progress pos=%lu ms", static_cast<unsigned long>(position_ms));
    const uint32_t duration_ms = (uint32_t)app.MusicDurationSeconds() * 1000u;
    app.Schedule([this, position_ms, duration_ms]() {
        auto network = Board::GetInstance().GetNetwork();
        if (!network) {
            return;
        }
        auto http = network->CreateHttp(0);
        http->SetHeader("Authorization", "Bearer " + token_);
        http->SetHeader("X-Device-Id", device_id_);
        http->SetHeader("Content-Type", "application/json");
        char buf[96];
        snprintf(buf, sizeof(buf), "{\"position_ms\":%lu,\"duration_ms\":%lu}",
                 static_cast<unsigned long>(position_ms),
                 static_cast<unsigned long>(duration_ms));
        http->SetContent(std::string(buf));
        if (auto opened = http->Open("POST", server_url_ + "/api/device/player/progress"); opened) {
            auto status = http->GetStatusCode();
            if (status && *status == 200) {
                http->ReadAll();
            }
            http->Close();
        }
    });
}

void LtvoxProtocol::OnVadStateChange(bool speaking) {
    if (!capturing_) {
        return;
    }
    if (speaking) {
        if (!vad_started_ && speech_samples_ == 0 && pcm_.size() > 4000u) {
            const size_t drop = pcm_.size() - 4000u;
            pcm_.erase(pcm_.begin(), pcm_.begin() + drop);
        }
        vad_started_ = true;
        ESP_LOGI(TAG, "VAD speaking start");
    } else if (vad_started_) {
        vad_started_ = false;
        if (speech_samples_ >= 9600u && pcm_.size() > 16000u / 10u) {
            ESP_LOGI(TAG, "VAD speaking end: stop listening spech=%u pcm=%u",
                     static_cast<unsigned>(speech_samples_),
                     static_cast<unsigned>(pcm_.size()));
            Application::GetInstance().StopListening();
        } else {
            ESP_LOGI(TAG, "VAD short ignore spech=%u",
                     static_cast<unsigned>(speech_samples_));
        }
    }
}

bool LtvoxProtocol::SyncTimeOnline() {
    auto network = Board::GetInstance().GetNetwork();
    if (!network || token_.empty()) return false;
    auto http = network->CreateHttp(0);
    http->SetTimeout(8000);
    http->SetHeader("Authorization", "Bearer " + token_);
    http->SetHeader("X-Device-Id", device_id_);
    http->SetHeader("Content-Type", "application/json");
    http->SetContent(std::string("{}"));
    if (auto opened = http->Open("POST", server_url_ + "/api/device/online"); !opened) {
        ESP_LOGE(TAG, "online open failed");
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
    return ok;
}

void LtvoxProtocol::SendOffline() {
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

bool LtvoxProtocol::PlayFromCatalog(const std::string& track_id, const std::string& fallback_url) {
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
        std::string url = ltvox_media_url(std::string(u->valuestring));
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
