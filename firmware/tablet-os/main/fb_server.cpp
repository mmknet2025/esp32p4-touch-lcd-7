#include "fb_server.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/time.h>

#include "board_display.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "lwip/ip4_addr.h"
#include "lwip/sockets.h"

namespace fb_server {

static const char *TAG = "fb_server";

static bool send_all(int sock, const void *data, size_t len)
{
    const uint8_t *p = static_cast<const uint8_t *>(data);
    size_t sent = 0;
    while (sent < len) {
        size_t chunk = len - sent;
        if (chunk > 16384) {
            chunk = 16384;
        }
        ssize_t n = send(sock, p + sent, chunk, 0);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

static void send_err_500(int client)
{
    static const char kErr[] =
        "HTTP/1.1 500 Internal Server Error\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n\r\n";
    send_all(client, kErr, sizeof(kErr) - 1);
}

static void send_err_403(int client)
{
    static const char kErr[] =
        "HTTP/1.1 403 Forbidden\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n\r\n";
    send_all(client, kErr, sizeof(kErr) - 1);
}

/* 轻量鉴权：开着这个服务等于把整屏像素（含聊天内容、密码输入框）暴露给局域网任意主机。
   请求必须同时满足「路径 = /fb.raw」与「token 正确」。
   Token 可在编译期覆盖：-DFB_SERVER_TOKEN=\"xxx\"；默认值不含 secret-scan 关注的模式。 */
#ifndef FB_SERVER_TOKEN
#define FB_SERVER_TOKEN "p4tablet-fb"
#endif

static bool ascii_ieq_prefix(const char *s, const char *prefix)
{
    while (*prefix) {
        char a = *s++;
        char b = *prefix++;
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

/* 按行查找请求头（大小写不敏感）：Python http.client 会把 header 名 capitalize 成
   X-fb-token，curl 则原样发送，二者都必须能通过。 */
static const char *find_header_value(const char *req, const char *name_with_colon)
{
    const char *p = req;
    while (p && *p) {
        if (ascii_ieq_prefix(p, name_with_colon)) {
            p += strlen(name_with_colon);
            while (*p == ' ' || *p == '\t') ++p;
            return p;
        }
        const char *eol = strchr(p, '\n');
        if (!eol) break;
        p = eol + 1;
    }
    return nullptr;
}

static bool token_ok(const char *req)
{
    const size_t want = strlen(FB_SERVER_TOKEN);
    /* 1) 查询参数：仅在首行请求行内匹配 GET /fb.raw?token=xxx，防请求头伪造绕过 */
    const char *line_end = strstr(req, "\r\n");
    const char *q = strstr(req, "token=");
    if (q && (!line_end || q < line_end)) {
        q += 6;
        size_t n = strcspn(q, " &\r\n");
        if (n == want && strncmp(q, FB_SERVER_TOKEN, n) == 0) {
            return true;
        }
    }
    /* 2) 请求头：X-FB-Token: xxx（大小写不敏感） */
    const char *h = find_header_value(req, "x-fb-token:");
    if (h) {
        size_t n = strcspn(h, "\r\n");
        if (n == want && strncmp(h, FB_SERVER_TOKEN, n) == 0) {
            return true;
        }
    }
    return false;
}

static void fb_server_task(void *arg)
{
    uint16_t port = static_cast<uint16_t>(reinterpret_cast<uintptr_t>(arg));

    int srv = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (srv < 0) {
        ESP_LOGE(TAG, "socket failed: errno=%d", errno);
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(srv, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "bind(:%u) failed: errno=%d", port, errno);
        close(srv);
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    if (listen(srv, 2) != 0) {
        ESP_LOGE(TAG, "listen failed: errno=%d", errno);
        close(srv);
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    char ip_str[20] = "0.0.0.0";
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip_info{};
    if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
        ip4addr_ntoa_r(reinterpret_cast<const ip4_addr_t *>(&ip_info.ip), ip_str, sizeof(ip_str));
    }
    ESP_LOGI(TAG, "FB screenshot server listening on http://%s:%u/fb.raw", ip_str, port);

    while (true) {
        sockaddr_in peer{};
        socklen_t peer_len = sizeof(peer);
        int client = accept(srv, reinterpret_cast<sockaddr *>(&peer), &peer_len);
        if (client < 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        timeval rcv_to{.tv_sec = 3, .tv_usec = 0};
        timeval snd_to{.tv_sec = 15, .tv_usec = 0};
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &rcv_to, sizeof(rcv_to));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &snd_to, sizeof(snd_to));

        char req_buf[1024] = {};
        ssize_t total_r = 0;
        while (total_r < static_cast<ssize_t>(sizeof(req_buf) - 1)) {
            ssize_t rlen = recv(client, req_buf + total_r, sizeof(req_buf) - 1 - total_r, 0);
            if (rlen <= 0) break;
            total_r += rlen;
            req_buf[total_r] = '\0';
            if (strstr(req_buf, "\r\n\r\n") != nullptr) break;
        }
        if (total_r <= 0 || strncmp(req_buf, "GET ", 4) != 0) {
            send_err_500(client);
            close(client);
            continue;
        }
        /* 只放行精确路径 GET /fb.raw（空格或 ?）+ 正确 token；其余一律 403 并断开。 */
        if (strncmp(req_buf, "GET /fb.raw", 11) != 0 ||
            (req_buf[11] != ' ' && req_buf[11] != '?') || !token_ok(req_buf)) {
            ESP_LOGW(TAG, "Denied framebuffer request (path/token mismatch)");
            send_err_403(client);
            close(client);
            continue;
        }

        esp_lcd_panel_handle_t panel = board_display_get_panel_handle();
        board_display_info_t info{};
        esp_err_t info_err = board_display_get_info(&info);
        uint16_t rot = board_display_get_rotation();

        size_t bpp_bytes = info.bits_per_pixel / 8;
        size_t fb_size = static_cast<size_t>(info.width) * info.height * bpp_bytes;

        if (!panel || info_err != ESP_OK || fb_size == 0 || bpp_bytes == 0) {
            send_err_500(client);
            close(client);
            continue;
        }

        uint8_t *snap = static_cast<uint8_t *>(heap_caps_malloc(fb_size, MALLOC_CAP_SPIRAM));
        if (!snap) {
            ESP_LOGE(TAG, "PSRAM alloc %u failed", static_cast<unsigned>(fb_size));
            send_err_500(client);
            close(client);
            continue;
        }

        bool copied = false;
        if (board_display_lock(3000)) {
            for (int r = 0; r < 3; ++r) {
                lv_obj_invalidate(lv_screen_active());
                lv_obj_invalidate(lv_layer_top());
                lv_refr_now(nullptr);
            }
            void *fb0 = nullptr;
            if (esp_lcd_dpi_panel_get_frame_buffer(panel, 1, &fb0) == ESP_OK && fb0) {
                memcpy(snap, fb0, fb_size);
                copied = true;
            }
            board_display_unlock();
        }

        if (!copied) {
            heap_caps_free(snap);
            send_err_500(client);
            close(client);
            continue;
        }

        char hdr[256];
        int hlen = snprintf(
            hdr, sizeof(hdr),
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/octet-stream\r\n"
            "X-Width: %u\r\n"
            "X-Height: %u\r\n"
            "X-Bpp: %u\r\n"
            "X-Rotation: %u\r\n"
            "Content-Length: %u\r\n"
            "Connection: close\r\n\r\n",
            static_cast<unsigned>(info.width),
            static_cast<unsigned>(info.height),
            static_cast<unsigned>(info.bits_per_pixel),
            static_cast<unsigned>(rot),
            static_cast<unsigned>(fb_size));

        if (hlen > 0 && send_all(client, hdr, static_cast<size_t>(hlen))) {
            send_all(client, snap, fb_size);
        }

        heap_caps_free(snap);
        close(client);
    }
}

void start(uint16_t port)
{
    static bool s_started = false;
    if (s_started) {
        return;
    }
    s_started = true;
    BaseType_t ok = xTaskCreateWithCaps(
        fb_server_task,
        "fb_http",
        16 * 1024,
        reinterpret_cast<void *>(static_cast<uintptr_t>(port)),
        3,
        nullptr,
        MALLOC_CAP_SPIRAM);
    if (ok != pdPASS) {
        s_started = false;
        ESP_LOGE(TAG, "Failed to start fb_http task in PSRAM");
    }
}

} // namespace fb_server
