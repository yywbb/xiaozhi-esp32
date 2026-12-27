#pragma once

#include <driver/i2s_std.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "distance_guard.h"

namespace tv {

class Screen {
public:
    void Initialize();
    void Show(Feedback feedback, bool online = false);
    void ConnectPhone(const char* ssid, const char* password);

private:
    void Draw(Feedback feedback, bool online, const char* ssid, const char* password);
    esp_lcd_panel_handle_t panel_ = nullptr;
    SemaphoreHandle_t transferred_ = nullptr;
    uint16_t* strip_ = nullptr;
    int previous_ = -1;
    int progress_ = -1;
    bool online_ = false;
};

class Speaker {
public:
    void Initialize();
    void Play() { xTaskNotifyGive(task_); }

private:
    void Run();
    i2s_chan_handle_t tx_ = nullptr;
    TaskHandle_t task_ = nullptr;
};

}  // namespace tv
