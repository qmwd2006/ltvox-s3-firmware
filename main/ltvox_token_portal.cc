#include "ltvox_token_portal.h"

#include "settings.h"

#include <esp_http_server.h>
#include <esp_log.h>
#include <cstring>

#define TAG "LtvoxTokenPortal"

static httpd_handle_t s_portal_server = NULL;

static const char portal_html[] =
    "<!DOCTYPE html><html><head><meta charset=utf-8><title>LTVOX Token</title></head>"
    "<body><h2>LTVOX 设备 Token 设置</h2>"
    "<p>当前设备：waveshare-s3-audio-board</p>"
    "<form action=\"/save\" method=\"post\">"
    "<p>Device Token：<input name=\"token\" maxlength=\"128\" size=\"72\"></p>"
    "<p><input type=\"submit\" value=\"保存\"></p>"
    "</form>"
    "<p>Token 为设备端 Bearer token，保存后重启设备生效。</p>"
    "</body></html>";

static const char portal_saved_html[] =
    "<!DOCTYPE html><html><head><meta charset=utf-8></head><body>"
    "<h2>已保存</h2><p>Device Token 已写入 NVS。请重启设备使新 token 生效。</p>"
    "</body></html>";

static const char portal_error_html[] =
    "<!DOCTYPE html><html><head><meta charset=utf-8></head><body>"
    "<h2>Token 无效</h2><p>Token 必须是 16-127 位十六进制字符。</p>"
    "<p><a href=\"/\">返回</a></p></body></html>";

static bool is_hex_char(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static bool valid_token(const char* token) {
    if (!token) return false;
    size_t len = 0;
    while (token[len] && len < 128) {
        if (!is_hex_char(token[len])) return false;
        ++len;
    }
    return len >= 16 && len < 128;
}

static bool form_value(const char* body, const char* name, char* out, size_t out_size) {
    size_t name_len = 0;
    while (name[name_len]) ++name_len;
    size_t pos = 0;
    while (body[pos]) {
        bool match = (pos == 0 || body[pos - 1] == '&');
        for (size_t i = 0; match && i < name_len; ++i) {
            if (body[pos + i] != name[i]) match = false;
        }
        if (match && body[pos + name_len] == '=') {
            size_t src = pos + name_len + 1;
            size_t dst = 0;
            while (body[src] && body[src] != '&' && body[src] != '\r' && body[src] != '\n' &&
                   dst + 1 < out_size) {
                out[dst++] = body[src++];
            }
            out[dst] = '\0';
            return dst > 0;
        }
        while (body[pos] && body[pos] != '&') ++pos;
        if (body[pos] == '&') ++pos;
    }
    return false;
}

static esp_err_t portal_root_handler(httpd_req_t* req) {
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req, portal_html);
    return ESP_OK;
}

static esp_err_t portal_save_handler(httpd_req_t* req) {
    char body[1024]; 
    size_t total = req->content_len;
    if (total >= sizeof(body)) total = sizeof(body) - 1;
    size_t cur = 0;
    while (cur < total) {
        int got = httpd_req_recv(req, body + cur, total - cur);
        if (got <= 0) break;
        cur += static_cast<size_t>(got);
    }
    body[cur] = '\0';

    char token[160] = {0};
    if (!form_value(body, "token", token, sizeof(token)) || !valid_token(token)) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_sendstr(req, portal_error_html);
        return ESP_OK;
    }

    Settings settings("ltvox", true);
    settings.SetString("device_token", std::string(token));
    ESP_LOGI(TAG, "device token saved from portal");
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req, portal_saved_html);
    return ESP_OK;
}

static esp_err_t portal_404_handler(httpd_req_t* req, httpd_err_code_t error) {
    (void)error;
    httpd_resp_set_status(req, "404 Not Found");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req, portal_html);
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

esp_err_t ltvox_token_portal_start(void) {
    if (s_portal_server != NULL) return ESP_OK;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 8080;
    cfg.max_uri_handlers = 8;
    cfg.max_open_sockets = 6;
    cfg.lru_purge_enable = true;
    esp_err_t err = httpd_start(&s_portal_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "token portal start failed: %d", err);
        return err;
    }
    httpd_register_uri_handler(s_portal_server, &portal_root_uri);
    httpd_register_uri_handler(s_portal_server, &portal_save_uri);
    httpd_register_err_handler(s_portal_server, HTTPD_404_NOT_FOUND, portal_404_handler);
    ESP_LOGI(TAG, "token portal listening on port 8080");
    return ESP_OK;
}
