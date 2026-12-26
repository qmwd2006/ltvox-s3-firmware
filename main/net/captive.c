#include "captive.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "lwip/inet.h"
#include "wifi_provisioning/manager.h"
#include "wifi_provisioning/scheme_softap.h"
#include "token.h"
#include "sdkconfig.h"

static const char *TAG = "ltvox/captive";
static httpd_handle_t s_portal_server = NULL;

static const char portal_html[] =
    "<!DOCTYPE html><html><head><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>LTVOX 配网</title></head><body>"
    "<h2>LTVOX 设备配网</h2>"
    "<form method=\"POST\" action=\"/save\">"
    "<p>Wi-Fi 名称 <input name=\"ssid\" maxlength=\"32\" required></p>"
    "<p>Wi-Fi 密码 <input name=\"password\" type=\"password\" maxlength=\"64\"></p>"
    "<p>Device Token <input name=\"token\" maxlength=\"128\"></p>"
    "<p>PoP <input name=\"pop\" value=\"ltvox1234\" maxlength=\"32\" required></p>"
    "<p><input type=\"submit\" value=\"保存并连接\"></p>"
    "</form></body></html>";

static const char portal_saved_html[] =
    "<html><head><meta name=\"viewport\" content=\"width=device-width\"></head>"
    "<body><h2>已保存</h2><p>设备正在连接路由器，请稍候。</p></body></html>";

static const char portal_error_html[] =
    "<html><body><h2>参数错误</h2><p>请检查 PoP 和参数。</p></body></html>";

static esp_err_t portal_root_handler(httpd_req_t *req)
{
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req, portal_html);
    return ESP_OK;
}

static bool is_hex(uint8_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static void url_decode(const char *src, char *dst, size_t dst_len)
{
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < dst_len; i++) {
        if (src[i] == '+') {
            dst[j++] = ' ';
        } else if (src[i] == '%' && is_hex((uint8_t)src[i + 1]) && is_hex((uint8_t)src[i + 2])) {
            uint8_t hi = (uint8_t)src[i + 1];
            uint8_t lo = (uint8_t)src[i + 2];
            hi = (hi <= '9') ? (hi - '0') : ((hi <= 'F') ? (hi - 'A' + 10) : (hi - 'a' + 10));
            lo = (lo <= '9') ? (lo - '0') : ((lo <= 'F') ? (lo - 'A' + 10) : (lo - 'a' + 10));
            dst[j++] = (char)((hi << 4) | lo);
            i += 2;
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

static bool form_value(const char *body, const char *name, char *out, size_t out_len)
{
    size_t name_len = strlen(name);
    const char *p = body;
    while (*p) {
        if ((p == body || p[-1] == '&') &&
            strncmp(p, name, name_len) == 0 && p[name_len] == '=') {
            p += name_len + 1;
            size_t i = 0;
            while (*p && *p != '&' && i + 1 < out_len) {
                out[i++] = *p++;
            }
            out[i] = '\0';
            url_decode(out, out, out_len);
            return true;
        }
        p++;
    }
    return false;
}

static esp_err_t portal_save_handler(httpd_req_t *req)
{
    char body[1024];
    size_t total = req->content_len;
    if (total >= sizeof(body)) total = sizeof(body) - 1;
    size_t cur = 0;
    while (cur < total) {
        int got = httpd_req_recv(req, body + cur, total - cur);
        if (got <= 0) break;
        cur += (size_t)got;
    }
    body[cur] = '\0';

    char ssid[33] = {0};
    char password[65] = {0};
    char token[160] = {0};
    char pop[33] = {0};
    if (!form_value(body, "ssid", ssid, sizeof(ssid)) ||
        !form_value(body, "pop", pop, sizeof(pop)) ||
        strcmp(pop, CONFIG_LTVOX_PROV_POP) != 0) {
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_sendstr(req, portal_error_html);
        return ESP_OK;
    }
    form_value(body, "password", password, sizeof(password));
    form_value(body, "token", token, sizeof(token));

    if (token[0] != '\0' && ltvox_token_save(token) != ESP_OK) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_sendstr(req, portal_error_html);
        return ESP_OK;
    }

    wifi_config_t wifi_cfg = {0};
    strlcpy((char *)wifi_cfg.sta.ssid, ssid, sizeof(wifi_cfg.sta.ssid));
    strlcpy((char *)wifi_cfg.sta.password, password, sizeof(wifi_cfg.sta.password));
    wifi_cfg.sta.threshold.authmode = password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wifi_prov_mgr_configure_sta(&wifi_cfg);

    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req, portal_saved_html);
    return ESP_OK;
}

static esp_err_t portal_404_handler(httpd_req_t *req, httpd_err_code_t error)
{
    (void)error;
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req, "<html><body>Redirecting to captive portal</body></html>");
    return ESP_OK;
}

static const httpd_uri_t portal_root_uri = {
    .uri = "/",
    .method = HTTP_GET,
    .handler = portal_root_handler,
    .user_ctx = NULL,
};

static const httpd_uri_t portal_save_uri = {
    .uri = "/save",
    .method = HTTP_POST,
    .handler = portal_save_handler,
    .user_ctx = NULL,
};

esp_err_t captice_portal_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.max_uri_handlers = 12;
    cfg.max_open_sockets = 13;
    cfg.lru_purge_enable = true;
    esp_err_t err = httpd_start(&s_portal_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTPD start failed: %s", esp_err_to_name(err));
        return err;
    }
    err = httpd_register_uri_handler(s_portal_server, &portal_root_uri);
    if (err != ESP_OK) ESP_LOGW(TAG, "register / failed: %s", esp_err_to_name(err));
    err = httpd_register_uri_handler(s_portal_server, &portal_save_uri);
    if (err != ESP_OK) ESP_LOGW(TAG, "register /save failed: %s", esp_err_to_name(err));
    httpd_register_err_handler(s_portal_server, HTTPD_404_NOT_FOUND, portal_404_handler);
    wifi_prov_scheme_softap_set_httpd_handle(&s_portal_server);
    ESP_LOGI(TAG, "captive portal started on port 80");
    return ESP_OK;
}

void captice_portal_configure_dhcp(void)
{
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (!netif) {
        ESP_LOGW(TAG, "AP netif not found for DHCP option 114");
        return;
    }
    esp_netif_ip_info_t ip_info;
    esp_netif_get_ip_info(netif, &ip_info);
    char ip_addr[16];
    inet_ntoa_r(ip_info.ip.addr, ip_addr, sizeof(ip_addr));
    char uri[40];
    snprintf(uri, sizeof(uri), "http://%s", ip_addr);
    esp_netif_dhcps_stop(netif);
    esp_netif_dhcps_option(netif, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI,
                           uri, strlen(uri));
    esp_netif_dhcps_start(netif);
    ESP_LOGI(TAG, "DHCP option 114: %s", uri);
}
