#include "feedback.h"

#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>
#include <src/libs/qrcode/qrcodegen.h>

#include <cstdio>
#include <cstring>

#include "config.h"

namespace tv {

extern const uint8_t artwork[] asm("_binary_states_lcd_start");
extern const uint8_t artwork_end[] asm("_binary_states_lcd_end");
extern const uint8_t reminder[] asm("_binary_reminder_pcm_start");
extern const uint8_t reminder_end[] asm("_binary_reminder_pcm_end");

constexpr int kStrip = 16;
constexpr int kWidth = DISPLAY_WIDTH;
constexpr int kHeight = DISPLAY_HEIGHT;
constexpr size_t kFrameBytes = 8 + kWidth * kHeight / 4;
constexpr size_t kFontOffset = (int(State::WifiError) + 1) * kFrameBytes;
constexpr size_t kGlyphBytes = 20 * 2;
static_assert(kHeight % kStrip == 0);

void Screen::Initialize() {
    ESP_ERROR_CHECK(artwork_end - artwork == kFontOffset + ('Z' - '-' + 1) * kGlyphBytes
                        ? ESP_OK
                        : ESP_ERR_INVALID_SIZE);
    transferred_ = xSemaphoreCreateBinary();
    strip_ = static_cast<uint16_t*>(heap_caps_malloc(kWidth * kStrip * 2, MALLOC_CAP_DMA));
    ESP_ERROR_CHECK(transferred_ && strip_ ? ESP_OK : ESP_ERR_NO_MEM);
    spi_bus_config_t bus = {};
    bus.mosi_io_num = DISPLAY_MOSI_PIN;
    bus.miso_io_num = -1;
    bus.sclk_io_num = DISPLAY_CLK_PIN;
    bus.quadwp_io_num = bus.quadhd_io_num = -1;
    bus.max_transfer_sz = kWidth * kStrip * 2;
    ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_spi_config_t io = {};
    io.cs_gpio_num = DISPLAY_CS_PIN;
    io.dc_gpio_num = DISPLAY_DC_PIN;
    io.spi_mode = DISPLAY_SPI_MODE;
    io.pclk_hz = 40000000;
    io.trans_queue_depth = 1;
    io.lcd_cmd_bits = io.lcd_param_bits = 8;
    io.user_ctx = transferred_;
    io.on_color_trans_done = [](esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*,
                                void* sem) {
        BaseType_t wake = pdFALSE;
        xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(sem), &wake);
        return wake == pdTRUE;
    };
    esp_lcd_panel_io_handle_t handle;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io, &handle));
    esp_lcd_panel_dev_config_t config = {};
    config.reset_gpio_num = DISPLAY_RST_PIN;
    config.rgb_ele_order = DISPLAY_RGB_ORDER;
    config.bits_per_pixel = 16;
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(handle, &config, &panel_));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, DISPLAY_INVERT_COLOR));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));
    ESP_ERROR_CHECK(gpio_set_direction(DISPLAY_BACKLIGHT_PIN, GPIO_MODE_OUTPUT));
}

void Screen::Show(Feedback feedback, bool online) { Draw(feedback, online, nullptr, nullptr); }

void Screen::ConnectPhone(const char* ssid, const char* password) {
    Draw({ssid ? State::PairWifi : State::OpenPage}, true, ssid, password);
}

// Compose each QR and the manual fallback on the LCD only. No credentials in logs.
void Screen::Draw(Feedback feedback, bool online, const char* ssid, const char* password) {
    const int state = static_cast<int>(feedback.state);
    const auto* data = artwork + state * kFrameBytes;
    uint16_t colors[4];
    memcpy(colors, data, sizeof(colors));
    const bool same = previous_ == state && online_ == online;
    if (same && progress_ == feedback.progress) {
        return;
    }
    uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(3)];
    int qrSize = 0;
    const bool pairing = feedback.state == State::PairWifi || feedback.state == State::OpenPage;
    if (pairing) {
        char payload[64] = "http://192.168.4.1/";
        if (ssid) {
            snprintf(payload, sizeof(payload), "WIFI:T:WPA;S:%s;P:%s;;", ssid, password);
        }
        uint8_t temp[sizeof(qr)];
        if (qrcodegen_encodeText(payload, temp, qr, qrcodegen_Ecc_MEDIUM, 1, 3, qrcodegen_Mask_AUTO,
                                 true)) {
            qrSize = qrcodegen_getSize(qr);
        }
    }
    // Draw only the bottom progress strip when the message has not changed.
    for (int y = same ? 208 : 0; y < kHeight; y += kStrip) {
        auto* row = data + 8 + y * kWidth / 4;
        for (int p = 0; p < kStrip * kWidth; ++p) {
            strip_[p] = colors[(row[p / 4] >> (6 - 2 * (p % 4))) & 3];
        }
        if (pairing) {
            for (int i = 0; i < kStrip; ++i) {
                const int line = y + i;
                auto* out = strip_ + i * kWidth;
                if (qrSize && line >= 31 && line < 179) {
                    const int pad = (37 - qrSize) / 2;
                    for (int x = 0; x < 37; ++x) {
                        bool dark = qrcodegen_getModule(qr, x - pad, (line - 31) / 4 - pad);
                        std::fill_n(out + 46 + x * 4, 4, dark ? 0 : 0xffff);
                    }
                }
                if (!ssid || line < 185 || (line - 185) % 25 >= 20) {
                    continue;
                }
                const char* text = line < 210 ? ssid : password;
                for (int j = 0; j < 12 && text[j]; ++j) {
                    auto* glyph = artwork + kFontOffset + (text[j] - '-') * kGlyphBytes;
                    auto* bits = glyph + (line - 185) % 25 * 2;
                    for (int bit = 0; bit < 12; ++bit) {
                        if (bits[bit / 8] & (128 >> (bit % 8))) {
                            out[62 + j * 13 + bit] = colors[3];
                        }
                    }
                }
            }
        } else if (online && y == 16) {
            for (int i = 1; i <= 9; ++i) {
                std::fill_n(strip_ + i * kWidth + 214, 9, colors[2]);
            }
        }
        if (y == 208 && feedback.progress > 0) {
            for (int line = 9; line < 13; ++line) {
                auto* bar = strip_ + kWidth * line + 20;
                std::fill_n(bar, 2 * feedback.progress, colors[2]);
            }
        }
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel_, 0, y, kWidth, y + kStrip, strip_));
        ESP_ERROR_CHECK(
            xSemaphoreTake(transferred_, pdMS_TO_TICKS(500)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT);
        if (same) {
            break;
        }
    }
    if (previous_ == -1) {
        ESP_ERROR_CHECK(gpio_set_level(DISPLAY_BACKLIGHT_PIN, !DISPLAY_BACKLIGHT_OUTPUT_INVERT));
    }
    previous_ = state;
    progress_ = feedback.progress;
    online_ = online;
}

void Speaker::Initialize() {
    // Only the transmitter is allocated. None of the microphone pins are configured.
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.auto_clear_after_cb = true;
    ESP_ERROR_CHECK(i2s_new_channel(&channel, &tx_, nullptr));
    i2s_std_config_t config = {};
    config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(16000);
    config.slot_cfg =
        I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    config.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    config.gpio_cfg.bclk = AUDIO_I2S_SPK_GPIO_BCLK;
    config.gpio_cfg.ws = AUDIO_I2S_SPK_GPIO_LRCK;
    config.gpio_cfg.dout = AUDIO_I2S_SPK_GPIO_DOUT;
    config.gpio_cfg.din = I2S_GPIO_UNUSED;
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_, &config));
    ESP_ERROR_CHECK(i2s_channel_enable(tx_));
    ESP_ERROR_CHECK(xTaskCreate([](void* p) { static_cast<Speaker*>(p)->Run(); }, "tv_voice", 4096,
                                this, 4, &task_) == pdPASS
                        ? ESP_OK
                        : ESP_ERR_NO_MEM);
}

void Speaker::Run() {
    constexpr size_t block = 256;
    int16_t stereo[block * 2];
    const auto count = static_cast<size_t>(reminder_end - reminder) / 2;
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        bool ok = true;
        for (size_t offset = 0; offset < count; offset += block) {
            const auto n = std::min(block, count - offset);
            for (size_t i = 0; i < n; ++i) {
                int16_t mono;
                memcpy(&mono, reminder + 2 * (offset + i), 2);
                stereo[i * 2] = stereo[i * 2 + 1] = mono;
            }
            size_t sent = 0;
            if (i2s_channel_write(tx_, stereo, n * 4, &sent, 500) != ESP_OK || sent != n * 4) {
                ok = false;
                break;
            }
        }
        ESP_LOGI("TVGuard", "voice=%s", ok ? "sent" : "error");
        ulTaskNotifyTake(pdTRUE, 0);
    }
}

}  // namespace tv
