#include "phone_panel.h"

#include <esp_check.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <bootloader_random.h>
#include <img_converters.h>

#include <cstdio>
#include <cstring>

#include "feedback.h"

namespace tv {
namespace {
constexpr char kTag[] = "TVPanel";
constexpr int64_t kLifeMs = 5 * 60 * 1000;
constexpr size_t kCapacity = 64 * 1024;
extern const char page[] asm("_binary_panel_html_start");
extern const char page_end[] asm("_binary_panel_html_end");

int64_t NowMs() { return esp_timer_get_time() / 1000; }

const char* Status(State state) {
    switch (state) {
        case State::Countdown:
            return "countdown";
        case State::Measuring:
            return "measuring";
        case State::OneFaceOnly:
            return "single";
        case State::HoldStill:
            return "hold";
        case State::Retry:
            return "retry";
        case State::SaveFailed:
            return "failed";
        case State::Saved:
            return "saved";
        case State::Normal:
            return "ok";
        case State::Approaching:
            return "near";
        case State::TooClose:
            return "alert";
        default:
            return "waiting";
    }
}

esp_err_t Empty(httpd_req_t* req, const char* status) {
    httpd_resp_set_status(req, status);
    return httpd_resp_send(req, nullptr, 0);
}

}  // namespace

bool PhonePanel::Expired() const { return NowMs() >= deadline_; }

esp_err_t PhonePanel::StartWifi() {
    // Obtain a fresh passphrase before powering up the radio. No ADC or other
    // RF peripheral runs in this board variant.
    constexpr char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    static_assert(sizeof(alphabet) == 33);
    uint8_t random[16];
    bootloader_random_enable();
    esp_fill_random(random, sizeof(random));
    bootloader_random_disable();
    memcpy(name_, "TV-", 3);
    for (int i = 0; i < 4; ++i) {
        name_[i + 3] = alphabet[random[i] & 31];
    }
    for (int i = 0; i < 12; ++i) {
        password_[i] = alphabet[random[i + 4] & 31];
    }

    static bool network_ready = false;
    if (!network_ready) {
        ESP_RETURN_ON_ERROR(esp_netif_init(), kTag, "netif");
        ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), kTag, "events");
        network_ready = true;
    }
    ap_ = esp_netif_create_default_wifi_ap();
    ESP_RETURN_ON_FALSE(ap_, ESP_ERR_NO_MEM, kTag, "AP interface");
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = 0;
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), kTag, "Wi-Fi init");
    initialized_ = true;
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), kTag, "Wi-Fi RAM");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_AP), kTag, "AP only");
    wifi_config_t config = {};
    memcpy(config.ap.ssid, name_, sizeof(name_));
    memcpy(config.ap.password, password_, sizeof(password_));
    config.ap.channel = 6;
    config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    config.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
    config.ap.max_connection = 1;
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &config), kTag, "AP settings");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), kTag, "AP start");
    started_ = true;
    return ESP_OK;
}

bool PhonePanel::Open() {
    if (Active())
        return true;
    jpeg_ = static_cast<uint8_t*>(heap_caps_malloc(kCapacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!jpeg_ || StartWifi() != ESP_OK) {
        Close();
        return false;
    }
    closing_ = false;
    deadline_ = NowMs() + kLifeMs;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_open_sockets = 3;
    config.max_uri_handlers = 3;
    config.max_resp_headers = 8;
    config.stack_size = 6144;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 2;
    config.send_wait_timeout = 2;
    if (httpd_start(&server_, &config) != ESP_OK) {
        Close();
        return false;
    }
    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = Handle, .user_ctx = this},
        {.uri = "/api/frame", .method = HTTP_GET, .handler = Handle, .user_ctx = this},
        {.uri = "/api/action", .method = HTTP_POST, .handler = Handle, .user_ctx = this},
    };
    for (const auto& route : routes) {
        if (httpd_register_uri_handler(server_, &route) != ESP_OK) {
            Close();
            return false;
        }
    }
    ESP_LOGI(kTag, "phone panel on, temporary AP only");
    return true;
}

void PhonePanel::Close() {
    closing_ = true;
    if (started_) {
        ESP_ERROR_CHECK(esp_wifi_stop());
        started_ = false;
    }
    if (server_) {
        ESP_ERROR_CHECK(httpd_stop(server_));
        server_ = nullptr;
    }
    if (initialized_) {
        ESP_ERROR_CHECK(esp_wifi_deinit());
        initialized_ = false;
    }
    if (ap_) {
        esp_netif_destroy_default_wifi(ap_);
        ap_ = nullptr;
    }
    if (jpeg_) {
        memset(jpeg_, 0, kCapacity);
        heap_caps_free(jpeg_);
        jpeg_ = nullptr;
    }
    memset(password_, 0, sizeof(password_));
    action_ = Action::None;
    slot_ = Slot::Idle;
    captured_ = 0;
    ESP_LOGI(kTag, "phone panel off");
}

esp_err_t PhonePanel::Handle(httpd_req_t* req) {
    auto& panel = *static_cast<PhonePanel*>(req->user_ctx);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, private");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "Cross-Origin-Resource-Policy", "same-origin");
    char host[24];
    if (panel.closing_ || panel.Expired() || req->content_len != 0 ||
        httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK ||
        (strcmp(host, "192.168.4.1") && strcmp(host, "192.168.4.1:80"))) {
        return Empty(req, "403 Forbidden");
    }
    if (!strcmp(req->uri, "/")) {
        httpd_resp_set_hdr(
            req, "Content-Security-Policy",
            "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
            "connect-src 'self'; img-src blob:; frame-ancestors 'none'; base-uri 'none'");
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        return httpd_resp_send(req, page, page_end - page);
    }

    // A cross-origin form or image tag cannot set this header. No CORS or OPTIONS.
    char value[16];
    if (httpd_req_get_hdr_value_str(req, "X-TV-Guard", value, sizeof(value)) != ESP_OK) {
        return Empty(req, "403 Forbidden");
    }
    if (req->method == HTTP_GET) {
        return !strcmp(value, "frame") ? panel.SendFrame(req) : Empty(req, "403 Forbidden");
    }
    Action action = Action::None;
    if (!strcmp(value, "play"))
        action = Action::Play;
    if (!strcmp(value, "rotate"))
        action = Action::Rotate;
    if (!strcmp(value, "calibrate"))
        action = Action::Calibrate;
    if (!strcmp(value, "close")) {
        // Let the phone receive the acknowledgement before the radio is stopped.
        const auto result = Empty(req, "202 Accepted");
        vTaskDelay(pdMS_TO_TICKS(100));
        panel.action_ = Action::Close;
        return result;
    }
    if (!strcmp(value, "10"))
        action = Action::M1;
    if (!strcmp(value, "15"))
        action = Action::M15;
    if (!strcmp(value, "20"))
        action = Action::M2;
    if (!strcmp(value, "25"))
        action = Action::M25;
    if (action == Action::None) {
        return Empty(req, "400 Bad Request");
    }
    Action expected = Action::None;
    if (!panel.action_.compare_exchange_strong(expected, action)) {
        return Empty(req, "409 Conflict");
    }
    return Empty(req, "202 Accepted");
}

esp_err_t PhonePanel::SendFrame(httpd_req_t* req) {
    // The HTTP task processes one request at a time. Only the camera task writes
    // a Requested slot. It never waits for the browser to finish reading it.
    if (slot_ == Slot::Idle)
        slot_ = Slot::Requested;
    const auto until = NowMs() + 1600;
    while (slot_ != Slot::Ready && NowMs() < until && !closing_ && !Expired()) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (closing_ || Expired())
        return Empty(req, "410 Gone");
    if (slot_ != Slot::Ready)
        return Empty(req, "204 No Content");

    esp_err_t ret;
    if (length_ && NowMs() - captured_ < 1600) {
        httpd_resp_set_type(req, "image/jpeg");
        httpd_resp_set_hdr(req, "X-TV-State", info_);
        ret = httpd_resp_send(req, reinterpret_cast<char*>(jpeg_), length_);
    } else {
        ret = Empty(req, "204 No Content");
    }
    memset(jpeg_, 0, length_);
    slot_ = Slot::Idle;
    return ret;
}

size_t PhonePanel::WriteJpeg(void* ctx, size_t index, const void* data, size_t len) {
    auto& panel = *static_cast<PhonePanel*>(ctx);
    if (!len)
        return 0;
    if (index != panel.length_ || index > kCapacity || len > kCapacity - index) {
        panel.length_ = kCapacity + 1;
        return 0;
    }
    memcpy(panel.jpeg_ + index, data, len);
    panel.length_ += len;
    return len;
}

void PhonePanel::Publish(camera_fb_t* frame, const Faces& faces, const DistanceGuard& guard,
                         Feedback feedback) {
    if (slot_ != Slot::Requested || Expired())
        return;
    length_ = 0;
    if (!frame2jpg_cb(frame, 75, WriteJpeg, this) || length_ > kCapacity) {
        memset(jpeg_, 0, kCapacity);
        length_ = 0;
    }
    captured_ = NowMs();
    snprintf(
        info_, sizeof(info_),
        R"({"state":"%s","progress":%d,"count":%d,"box":[%d,%d,%d,%d],"trigger":%d,"dm":%d,"seconds":%d})",
        Status(feedback.state), feedback.progress, faces.count, faces.x, faces.y, faces.width,
        faces.height, guard.TriggerWidth(), guard.PresetDm(),
        int((deadline_ - captured_ + 999) / 1000));
    slot_ = Slot::Ready;
}

void PhonePanel::Show(Screen& screen, Feedback feedback) const {
    if (!Active() || (captured_ && NowMs() - captured_ < 3000)) {
        screen.Show(feedback, Active());
        return;
    }
    wifi_sta_list_t stations = {};
    if (esp_wifi_ap_get_sta_list(&stations) == ESP_OK && stations.num > 0) {
        screen.ConnectPhone(nullptr, nullptr);
    } else {
        screen.ConnectPhone(name_, password_);
    }
}

}  // namespace tv
