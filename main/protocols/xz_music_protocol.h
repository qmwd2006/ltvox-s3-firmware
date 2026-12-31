#ifndef XZ_MUSIC_PROTOCOL_H
#define XZ_MUSIC_PROTOCOL_H

#include "protocol.h"
#include <web_socket.h>
#include <memory>
#include <mutex>

class XzMusicProtocol : public Protocol {
public:
    XzMusicProtocol();
    ~XzMusicProtocol() = default;

    bool Start() override;
    bool OpenAudioChannel() override;
    void CloseAudioChannel(bool send_goodbye = true) override;
    bool IsAudioChannelOpened() const override { return channel_open_; }
    bool UusesRawPcmUplink() const override { return true; }
    void SetPcmPlaybackCallback(std::function<void(std::vector<int16_t>&&)> cb) override {
        pcm_playback_callback_ = cb;
    }
    void OnPlaybackProgress(uint32_t playback_id, uint32_t position_ms) override;
    void OnVadStateChange(bool speaking) override;
    void SendOffline() override;
    bool SendAudio(std::unique_ptr<AudioStreamPacket> packet) override;
    bool CheckFirmware(std::string& url, std::string& version) override;
    void ReportBattery() override;
    void EnsureControlChannel() override;
    void Tick() override;

protected:
    bool SendText(const std::string& text) override;

private:
    bool UploadVoice();
    bool SyncTimeOnline();
    bool PlayFromCatalog(const std::string& track_id, const std::string& fallback_url);
    void PlayWavUrl(const std::string& url);
    void PlayWavBytes(const std::vector<uint8_t>& bytes);
    void PlayLocalWav(const uint8_t* bytes, size_t len);
    void PromptOtaUnreachable();
    bool SendWsText(const std::string& text);
    std::shared_ptr<WebSocket> GetControlWs();
    void HandleWsMessage(const char* data, size_t len, bool binary);
    void HandleWsText(const std::string& text);
    void ApplyResponseJson(const cJSON* root);

    std::string server_url_;
    std::string device_id_;
    std::string token_;
    bool channel_open_ = false;
    bool capturing_ = false;
    bool vad_started_ = false;
    size_t speech_samples_ = 0;
    size_t silence_samples_ = 0;
    bool vad_end_pending_ = false;
    size_t vad_end_speech_ = 0;
    size_t vad_end_samples_ = 0;
    std::string wav_body_;
    std::vector<uint8_t> preroll_;
    std::function<void(std::vector<int16_t>&&)> pcm_playback_callback_;
    uint32_t last_progress_seconds_ = 0;
    uint32_t last_progress_battery_seconds_ = 0;
    std::shared_ptr<WebSocket> control_ws_;
    std::mutex ws_ptr_mutex_;
    std::mutex ws_send_mutex_;
    bool ws_connected_ = false;
    bool ws_voice_active_ = false;
    uint32_t last_ws_heartbeat_seconds_ = 0;
    int last_volume_ = 60;
    bool ota_unreachable_prompted_ = false;
};

#endif  // XZ_MUSIC_PROTOCOL_H
