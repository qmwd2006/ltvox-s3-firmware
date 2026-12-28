set(SOURCES
    "./main.c"
    "./hardeware_driver/bsp_board.c"
    "./speech_det_driver/mic_speech.c"
    "./audio_play_driver/audio_driver.c"
    "./audio_play_driver/mp3_resampler.c"
    "./tca9555_driver/tca9555_driver.c"
    "./button_driver/button_driver.c"
    "./rgb_led_driver/rgb_led_driver.c"
    "./net/wifi.c"
    "./net/xz_music_api.c"
    "./net/ota.c"
    "./net/token.c"
    "./net/captive.c"
    "./audio/audio_io.c"
    "./audio/wav_format.c"
    "./net/ota_codec.c"
    "./net/portal_form.c"
    "./rgb_led_driver/led_brightness.c"
)

set(INCLUDE_DIRS
    "."
    "./hardeware_driver"
    "./speech_det_driver"
    "./audio_play_driver"
    "./tca9555_driver"
    "./button_driver"
    "./rgb_led_driver"
    "./net"
    "./audio"
)

idf_component_register(
    SRCS ${SOURCES}
    INCLUDE_DIRS ${INCLUDE_DIRS}
    REQUIRES json esp_http_server esp_http_client esp-tls nvs_flash esp_wifi esp_netif esp_event fatfs wifi_provisioning app_update
)
