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

This repository starts from the board bring-up and ESP-SR audio pipeline. The
server protocol and MP3 streaming are the next integration steps.

Implemented/ported:

- board initialization, I2C/I2S, ES7210, ES8311;
- TCA9555, buttons and RGB LED support;
- ESP-SR AFE wake-word pipeline;
- built-in `wn9_nihaoxiaozhi_tts` "你好小智" wake word configuration;
- AEC enabled in the AFE configuration.

Not yet implemented:

- Wi-Fi provisioning and HTTPS API client;
- `/api/device/voice` upload and TTS reply playback;
- remote MP3 streaming;
- device progress reporting;
- OTA and deep-sleep policy.

## Build

ESP-IDF 5.5.1 or newer:

```sh
idf.py set-target esp32s3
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

## Server

Server: <https://music-player.cleanssh.com>

Device API contract and server repository are separate from this firmware
repository. Do not commit Wi-Fi credentials or device tokens.

## Third-party code

Board support and demo drivers are derived from the Waveshare
ESP32-S3-AUDIO-Board example package. See `THIRD_PARTY_NOTICES.md`.
