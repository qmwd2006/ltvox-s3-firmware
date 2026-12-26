# ltvox-s3-firmware

ESP32-S3 Audio Board firmware for the ltvox voice music player.

Target board:

- Waveshare ESP32-S3-AUDIO-Board
- ESP32-S3R8, 16 MB flash, 8 MB PSRAM
- ES7210 dual microphone ADC
- ES8311 DAC and speaker amplifier
- TCA9555 PA/KEY IO expander
- 7 x WS2812 RGB LEDs

The device is an audio terminal. ASR, NLU, TTS, catalog, history and playback
state stay on the ltvox server.

## Status

Implemented:

- board initialization, I2C/I2S, ES7210, ES8311;
- TCA9555, buttons and RGB LED support;
- ESP-SR AFE wake-word pipeline;
- built-in `wn9_nihaoxiaozhi_tts` "你好小智" wake word configuration;
- AEC enabled in the AFE configuration;
- Wi-Fi station connection from menuconfig;
- authenticated `/api/device/voice` upload;
- TTS reply WAV download and speaker playback;
- MP3 media download and local playback;
- K1 push-to-talk, K2 play/pause, K3 next/previous;
- device-side `/api/device/player` for hardware controls;
- MP3 progress reporting to `/api/device/player/progress` every 5 seconds.

Remaining for a production release:

- Wi-Fi provisioning UI/flow;
- OTA;
- deep-sleep policy;
- real-board AEC/wake-word tuning and latency measurement.

## Build

ESP-IDF 5.5.1 or newer:

```sh
idf.py set-target esp32s3
idf.py menuconfig   # ltvox device -> Wi-Fi and device token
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

The AFE uses the board's `RMNM` input layout and enables AEC. Wake word is the
ESP-SR built-in model configured in `sdkconfig`:

```text
CONFIG_SR_WN_WN9_NIHAOXIAOZHI_TTS=y
```

The model partition is defined in `partitions.csv`.

## Wi-Fi provisioning

On an unprovisioned board, open:

```text
idf.py menuconfig
→ ltvox device
→ Provisioning transport
```

Choose one:

```text
SoftAP   default
BLE      requires CONFIG_BT_ENABLED / NimBLE
```

The SoftAP/BLE service is named `LTVOX-XXXX`. The default PoP is:

```text
ltvox1234
```

Change `LTVOX_PROV_POP` for a real deployment. After credentials are supplied,
the device stores them in NVS and connects as a station.

## Server

Server: <https://music-player.cleanssh.com>

Device API contract and server repository are separate from this firmware
repository. Do not commit Wi-Fi credentials or device tokens.

## Third-party code

Board support and demo drivers are derived from the Waveshare
ESP32-S3-AUDIO-Board example package. See `THIRD_PARTY_NOTICES.md`.
