#include <esp_camera.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_timer.h>
#include <nvs_flash.h>
#include <human_face_detect.hpp>

#include <atomic>

#include "board.h"
#include "button.h"
#include "config.h"
#include "feedback.h"

namespace {
constexpr char kTag[] = "TVGuard";
constexpr char kNamespace[] = "tv_guard";
constexpr char kReference[] = "width_qvga_v1";

// Store a single signed width. Negative means that the module is mounted upside down.
int LoadReference() {
    nvs_handle_t handle;
    if (nvs_open(kNamespace, NVS_READONLY, &handle) != ESP_OK) {
        return 0;
    }
    int32_t value = 0;
    auto err = nvs_get_i32(handle, kReference, &value);
    nvs_close(handle);
    return err == ESP_OK && value >= -200 && value <= 200 ? value : 0;
}

bool SaveReference(int value) {
    nvs_handle_t handle;
    if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    bool success = nvs_set_i32(handle, kReference, value) == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return success;
}

esp_err_t StartCamera() {
    camera_config_t config = {};
    config.pin_d0 = CAMERA_PIN_D0;
    config.pin_d1 = CAMERA_PIN_D1;
    config.pin_d2 = CAMERA_PIN_D2;
    config.pin_d3 = CAMERA_PIN_D3;
    config.pin_d4 = CAMERA_PIN_D4;
    config.pin_d5 = CAMERA_PIN_D5;
    config.pin_d6 = CAMERA_PIN_D6;
    config.pin_d7 = CAMERA_PIN_D7;
    config.pin_xclk = CAMERA_PIN_XCLK;
    config.pin_pclk = CAMERA_PIN_PCLK;
    config.pin_vsync = CAMERA_PIN_VSYNC;
    config.pin_href = CAMERA_PIN_HREF;
    config.pin_sccb_sda = CAMERA_PIN_SIOD;
    config.pin_sccb_scl = CAMERA_PIN_SIOC;
    config.pin_pwdn = CAMERA_PIN_PWDN;
    config.pin_reset = CAMERA_PIN_RESET;
    config.xclk_freq_hz = XCLK_FREQ_HZ;
    config.pixel_format = PIXFORMAT_RGB565;
    config.frame_size = FRAMESIZE_QVGA;
    config.fb_count = 1;
    config.fb_location = CAMERA_FB_IN_PSRAM;
    config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
    return esp_camera_init(&config);
}

tv::Faces Detect(HumanFaceDetect& detector, camera_fb_t* frame, bool rotated) {
    auto* pixels = reinterpret_cast<uint16_t*>(frame->buf);
    if (rotated) {
        std::reverse(pixels, pixels + 320 * 240);
    }
    dl::image::img_t image = {pixels, 320, 240, dl::image::DL_IMAGE_PIX_TYPE_RGB565BE};
    tv::Faces faces;
    for (const auto& hit : detector.run(image)) {
        if (hit.box.size() >= 4) {
            faces.Add(hit.box[0], hit.box[1], hit.box[2], hit.box[3], hit.score);
        }
    }
    return faces;
}

void ConfirmBoot() {
    auto* running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
    }
    ESP_LOGI(kTag, "ready slot=%s offline qvga model=pico416", running->label);
}
}  // namespace

class TvBoard final : public Board {
public:
    std::string GetBoardType() override { return BOARD_TYPE; }
    std::string GetBoardJson() override { return R"({"type":")" BOARD_TYPE R"("})"; }
    std::string GetDeviceStatusJson() override { return "{}"; }
    AudioCodec* GetAudioCodec() override { return nullptr; }
    NetworkInterface* GetNetwork() override { return nullptr; }
    const char* GetNetworkStateIcon() override { return ""; }
    void StartNetwork() override {}
    void SetPowerSaveLevel(PowerSaveLevel) override {}

    void Run() {
        screen_.Initialize();
        speaker_.Initialize();
        button_.OnLongPress([this] { calibrate_ = true; });
        button_.OnClick([this] { speaker_.Play(); });
        if (StartCamera() != ESP_OK) {
            screen_.Show({tv::State::CameraError});
            ESP_LOGE(kTag, "camera init failed");
            vTaskDelay(pdMS_TO_TICKS(4000));
            esp_restart();
        }

        int saved = LoadReference();
        tv::DistanceGuard guard(std::abs(saved));
        bool rotated = saved < 0;
        HumanFaceDetect detector(HumanFaceDetect::ESPDET_PICO_416_416_FACE, false);
        unsigned frames = 0;
        unsigned misses = 0;
        unsigned errors = 0;
        int64_t last_report = 0;
        while (true) {
            auto* frame = esp_camera_fb_get();
            if (!frame || frame->format != PIXFORMAT_RGB565 || frame->width != 320 ||
                frame->height != 240 || frame->len < 320 * 240 * 2) {
                if (frame) {
                    esp_camera_fb_return(frame);
                }
                ESP_LOGE(kTag, "camera frame error");
                screen_.Show({tv::State::CameraError});
                if (++errors >= 3) {
                    esp_restart();
                }
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
            errors = 0;
            if (calibrate_.exchange(false)) {
                guard.Calibrate(esp_timer_get_time() / 1000);
                misses = 0;
            }
            auto faces = Detect(detector, frame, rotated);
            esp_camera_fb_return(frame);
            const int64_t now = esp_timer_get_time() / 1000;
            auto result = guard.Update(now, faces, [&](int width) {
                int candidate = rotated ? -width : width;
                if (!SaveReference(candidate)) {
                    return false;
                }
                saved = candidate;
                return true;
            });
            // Try the other mounting direction only while calibrating. Never change
            // a working orientation during normal monitoring or failed calibration.
            if (!guard.Calibrating()) {
                rotated = saved < 0;
            } else if (faces.count) {
                misses = 0;
            } else if (++misses >= 3) {
                rotated = !rotated;
                misses = 0;
            }
            screen_.Show(result);
            if (result.speak) {
                speaker_.Play();
            }
            if (++frames == 3) {
                ConfirmBoot();
            }
            if (now - last_report >= 10000 || frames == 1) {
                ESP_LOGI(kTag, "frames=%u calibrated=%d free=%u stack=%u", frames,
                         guard.Reference() > 0, (unsigned)esp_get_free_heap_size(),
                         (unsigned)uxTaskGetStackHighWaterMark(nullptr));
                last_report = now;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }

private:
    Button button_{BOOT_BUTTON_GPIO, false, 2000};
    tv::Screen screen_;
    tv::Speaker speaker_;
    std::atomic<bool> calibrate_{false};
};

DECLARE_BOARD(TvBoard);

extern "C" void app_main() {
    // Never erase the original assistant's settings on NVS errors.
    ESP_ERROR_CHECK(nvs_flash_init());
    static_cast<TvBoard&>(Board::GetInstance()).Run();
}
