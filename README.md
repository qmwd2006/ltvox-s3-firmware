# xz-music-firmware

ESP32-S3 Audio Board firmware for the xz_music voice music player.

Target board:

- Waveshare ESP32-S3-AUDIO-Board
- ESP32-S3R8, 16 MB flash, 8 MB PSRAM
- ES7210 dual microphone ADC
- ES8311 DAC and speaker amplifier
- TCA9555 PA/KEY IO expander
- 7 x WS2812 RGB LEDs

The device is an audio terminal. ASR, NLU, TTS, catalog, history and playback
state stay on the xz_music server.

## Status

Implemented:

- board initialization, I2C/I2S, ES7210, ES8311;
- TCA9555, buttons and RGB LED support;
- ESP-SR AFE wake-word pipeline;
- built-in `wn9_nihaoxiaozhi_tts` "你好小智" wake word configuration;
- AEC enabled in the AFE configuration;
- BLE / SoftAP Wi-Fi provisioning via ESP-IDF `wifi_provisioning`;
- authenticated `/api/device/voice` upload;
- TTS reply WAV download and speaker playback;
- MP3 HTTP streaming from `/api/device/media` (raw input callback, no SD cache);
- K1 push-to-talk, K2 play/pause, K3 next/previous;
- device-side `/api/device/player` for hardware controls;
- MP3 progress reporting to `/api/device/player/progress` every 5 seconds;
- MP3 streaming uses an authenticated HTTP read callback directly into the GMF decoder;
- stream retry uses HTTP Range from the exact byte position after a read error;
- boot state restore: reads `/api/device/state`, applies volume and starts the saved current track;
- automatic OTA checks are skipped during capture and TTS playback;
- TTS/MP3 playback arbitration: TTS takes priority, MP3 pauses under TTS and resumes or applies the pending command afterward;
- HTTP OTA with factory + two OTA application partitions;
- automatic OTA check after boot and every 6 hours (configurable).

Remaining for a production release:

- deep-sleep policy;
- real-board AEC/wake-word tuning and latency measurement;
- signed firmware images / secure boot.

## Build

ESP-IDF 5.5.1 or newer:

```sh
idf.py set-target esp32s3
idf.py menuconfig   # xz_music device -> Wi-Fi and device token
idf.py build
```

The GitHub Actions workflow builds the same project in the official
`espressif/idf:release-v5.5` container.

## Hardware notes

Key pins:

| Function | Pin |
|---|---|
| I2C SCL/SDA | GPIO10 / GPIO11 |
| I2S MCLK | GPIO12 |
| I2S SCLK | GPIO13 |
| I2S LRCK | GPIO14 |
| I2S DOUT | GPIO15 |
| I2S DIN | GPIO16 |
| PA_EN | TCA9555 EXIO8 |
| KEY1/2/3 | TCA9555 EXIO9/10/11 |
| RGB | GPIO38 |

The board shares one I2S bus between ES7210 capture and ES8311 playback. The
current audio format is 16 kHz, stereo, 32-bit I2S with 16-bit PCM data.

## Audio front-end

The AFE uses the measured board TDM layout `MRMN` and enables AEC:

```text
slot 0  microphone 1
slot 1  MIC3 loopback reference (ES8311 speaker output)
slot 2  microphone 2
slot 3  unused
```

`CONFIG_XZ_MUSIC_AFE_INTPUT_FORMAT` is configurable; use `RMNM` only for a board
revision where the reference is on slot 0. The ES7210 recording gain is 30 dB
for the loopback channel. Wake word is the ESP-SR built-in model configured in
`sdkconfig`:

```text
CONFIG_SR_WN_WN9_NIHAOXIAOZHI_TTS=y
```

The model partition is defined in `partitions.csv`.

## Wi-Fi provisioning

On an unprovisioned board, open:

```text
idf.py menuconfig
→ xz_music device
→ Provisioning transport
```

Choose one:

```text
SoftAP   default
BLE      requires CONFIG_BT_ENABLED / NimBLE
```

The SoftAP/BLE service is named `XZ_MUSIC-XXXX`. During provisioning, target
custom endpoint `custom-data` (`esp_prov.py --custom_data`) with the device token (hex/JSON string) before sending
Wi-Fi credentials. It is stored in NVS under namespace `xz_music`, key
`device_token`, and used for all device API calls.

The default PoP is:

```text
xz_music1234
```

Change `XZ_MUSIC_PROV_POP` for a real deployment. After credentials are supplied,
the device stores them in NVS and connects as a station.

Hold K2 + K3 together for `XZ_MUSIC_FACTORY_RESET_MS` (default 5000 ms) to stop
playback, erase the NVS provisioning credentials and restart into provisioning
mode.

## OTA

Partition layout:

```text
factory 3 MB
ota_0   3 MB
ota_1   3 MB
model   5900 KB
```

The Actions artifact app image is `build/factory_01.bin`; serve it as
`--firmware-file` with `--firmware-version 0.1.0`.

`main/net/ota.c` downloads `/api/device/firmware`, verifies its checksum from
`X-Firmware-CRC32` while writing, then verifies the image with
`esp_ota_end()`, sets the next boot partition and reboots. The current image
version is `PROJECT_VER` and is sent as `X-Current-Version`; the server returns
`204` when the version is unchanged.

The device checks automatically after Wi-Fi is connected and then every
`XZ_MUSIC_OTA_CHECK_INTERVAL_MIN` minutes. A server command with
`player_command.type == "ota"` also starts an update.

## Server

Server: <https://music-player.cleanssh.com>

Device API contract and server repository are separate from this firmware
repository. Do not commit Wi-Fi credentials or device tokens.

## Third-party code

Board support and demo drivers are derived from the Waveshare
ESP32-S3-AUDIO-Board example package. See `THIRD_PARTY_NOTICES.md`.
