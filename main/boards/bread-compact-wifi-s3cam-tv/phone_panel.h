#pragma once

#include <esp_camera.h>
#include <esp_http_server.h>
#include <esp_netif.h>

#include <atomic>

#include "distance_guard.h"

namespace tv {

class Screen;

// The camera loop owns Wi-Fi lifecycle, settings and display. The HTTP task can
// request one frame or queue one button action, never take the camera itself.
class PhonePanel {
public:
    enum class Action {
        None,
        Calibrate,
        Play,
        Close,
        Rotate,
        M1 = 10,
        M15 = 15,
        M2 = 20,
        M25 = 25
    };

    bool Open();
    void Close();
    bool Active() const { return server_ != nullptr; }
    bool Expired() const;
    Action TakeAction() { return action_.exchange(Action::None); }
    void Publish(camera_fb_t* frame, const Faces& faces, const DistanceGuard& guard,
                 Feedback feedback);
    void Show(Screen& screen, Feedback feedback) const;

private:
    enum class Slot { Idle, Requested, Ready };
    static esp_err_t Handle(httpd_req_t* req);
    esp_err_t SendFrame(httpd_req_t* req);
    static size_t WriteJpeg(void* ctx, size_t index, const void* data, size_t len);
    esp_err_t StartWifi();

    httpd_handle_t server_ = nullptr;
    esp_netif_t* ap_ = nullptr;
    bool initialized_ = false;
    bool started_ = false;
    int64_t deadline_ = 0;
    char name_[8] = {};
    char password_[13] = {};
    std::atomic<bool> closing_{false};
    std::atomic<Action> action_{Action::None};
    std::atomic<Slot> slot_{Slot::Idle};
    uint8_t* jpeg_ = nullptr;
    size_t length_ = 0;
    char info_[192] = {};
    int64_t captured_ = 0;
};

}  // namespace tv
