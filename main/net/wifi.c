#include "wifi.h"

#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "wifi_provisioning/manager.h"
#include "token.h"
#include "captive.h"

#if CONFIG_XZ_MUSIC_PROV_BLE
#include "wifi_provisioning/scheme_ble.h"
#else
#include "wifi_provisioning/scheme_softap.h"
#endif

static const char *TAG = "xz_music/wifi";
static EventGroupHandle_t s_wifi_events;
static bool s_connected;
static bool s_provisioning;

#define WIFI_CONNECTED_BIT BIT0

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_PROV_EVENT) {
        switch (id) {
        case WIFI_PROV_START:
            ESP_LOGI(TAG, "provisioning started");
            s_provisioning = true;
            break;
        case WIFI_PROV_CRED_RECV: {
            wifi_sta_config_t *cfg = (wifi_sta_config_t *)data;
            ESP_LOGI(TAG, "received credentials for SSID '%s'", (char *)cfg->ssid);
            break;
        }
        case WIFI_PROV_CRED_FAIL: {
            wifi_prov_sta_fail_reason_t *reason = (wifi_prov_sta_fail_reason_t *)data;
            ESP_LOGE(TAG, "provisioning failed: %s",
                     *reason == WIFI_PROV_STA_AUTH_ERROR ? "auth error" : "AP not found");
            break;
        }
        case WIFI_PROV_CRED_SUCCESS:
            ESP_LOGI(TAG, "provisioning successful");
            s_provisioning = false;
            break;
        case WIFI_PROV_END:
            ESP_LOGI(TAG, "provisioning ended");
            s_provisioning = false;
            wifi_prov_mgr_deinit();
            break;
        default:
            break;
        }
    } else if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            esp_wifi_connect();
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            s_connected = false;
            ESP_LOGW(TAG, "Wi-Fi disconnected; reconnecting");
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got IP " IPSTR, IP2STR(&event->ip_info.ip));
        s_connected = true;
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static void make_service_name(char *out, size_t out_len)
{
    uint8_t mac[6] = {0};
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    snprintf(out, out_len, "XZ_MUSIC-%02X%02X", mac[4], mac[5]);
}

esp_err_t xz_music_wifi_start(void)
{
    s_wifi_events = xEventGroupCreate();
    if (!s_wifi_events) return ESP_ERR_NO_MEM;

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) return err;

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
#if !CONFIG_XZ_MUSIC_PROV_BLE
    esp_netif_create_default_wifi_ap();
#endif

    wifi_init_config_t wifi_init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_init));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_PROV_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    wifi_prov_mgr_config_t prov_cfg = {
#if CONFIG_XZ_MUSIC_PROV_BLE
        .scheme = wifi_prov_scheme_ble,
        .scheme_event_handler = WIFI_PROV_SCHEME_BLE_EVENT_HANDLER_FREE_BTDM,
#else
        .scheme = wifi_prov_scheme_softap,
        .scheme_event_handler = WIFI_PROV_EVENT_HANDLER_NONE,
#endif
    };
    ESP_ERROR_CHECK(wifi_prov_mgr_init(prov_cfg));

    bool provisioned = false;
    ESP_ERROR_CHECK(wifi_prov_mgr_is_provisioned(&provisioned));
    if (provisioned) {
        ESP_LOGI(TAG, "already provisioned; starting STA");
        wifi_prov_mgr_deinit();
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_start());
        return ESP_OK;
    }

    char service_name[24];
    make_service_name(service_name, sizeof(service_name));
    const char *pop = CONFIG_XZ_MUSIC_PROV_POP;
    ESP_LOGI(TAG, "starting provisioning AP/BLE '%s'", service_name);
    ESP_LOGI(TAG, "provisioning PoP: %s", pop);
#if CONFIG_XZ_MUSIC_PROV_BLE
    ESP_LOGI(TAG, "transport: BLE");
#else
    ESP_LOGI(TAG, "transport: SoftAP");
#endif
    wifi_prov_mgr_endpoint_create("custom-data");
#if !CONFIG_XZ_MUSIC_PROV_BLE
    captice_portal_start();
#endif
    esp_err_t start_err = wifi_prov_mgr_start_provisioning(
        WIFI_PROV_SECURITY_1, (const void *)pop, service_name, NULL);
    if (start_err == ESP_OK) {
        wifi_prov_mgr_endpoint_register("custom-data", xz_music_token_endpoint, NULL);
#if !CONFIG_XZ_MUSIC_PROV_BLE
        captice_portal_configure_dhcp();
#endif
    }
#if CONFIG_XZ_MUSIC_PROV_BLE
    printf("Copy paste the below URL in a browser for QR provisioning.\n"
           "https://espressif.github.io/esp-jumpstart/qrcode.html?data={\"ver\":\"v1\",\"name\":\"%s\",\"pop\":\"%s\",\"transport\":\"ble\"}\n",
           service_name, pop);
#else
    printf("Copy paste the below URL in a browser for QR provisioning.\n"
           "https://espressif.github.io/esp-jumpstart/qrcode.html?data={\"ver\":\"v1\",\"name\":\"%s\",\"pop\":\"%s\",\"transport\":\"softap\"}\n",
           service_name, pop);
#endif
    return start_err == ESP_OK ? ESP_ERR_NOT_FINISHED : start_err;
}

bool xz_music_wifi_connected(void)
{
    return s_connected;
}

esp_err_t xz_music_wifi_reset(void)
{
    ESP_LOGI(TAG, "resetting Wi-Fi credentials and NVS partition");
    s_connected = false;
    wifi_prov_mgr_stop_provisioning();
    esp_err_t err = wifi_prov_mgr_reset_provisioning();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "wifi settings restore returned %d", err);
    }
    nvs_flash_erase();
    nvs_flash_init();
    return ESP_OK;
}
