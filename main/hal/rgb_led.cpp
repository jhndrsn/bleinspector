#include "hal/rgb_led.h"

#include "boards/board_config.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace hal {

static const char* TAG = "rgb_led";

esp_err_t RgbLed::init() {
    // 1. Enable WS2812 power rail (GPIO7 HIGH on LOLIN S3 Mini Pro)
    if (board::kRgbPowerPin != GPIO_NUM_NC) {
        gpio_config_t io_conf = {};
        io_conf.pin_bit_mask = (1ULL << board::kRgbPowerPin);
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.intr_type = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&io_conf));
        gpio_set_level(board::kRgbPowerPin, 1);
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    // 2. Configure RMT TX channel at 10 MHz (0.1 us per tick) for WS2812
    rmt_tx_channel_config_t tx_cfg = {};
    tx_cfg.gpio_num = board::kRgbDataPin;
    tx_cfg.clk_src = RMT_CLK_SRC_DEFAULT;
    tx_cfg.resolution_hz = 10 * 1000 * 1000;
    tx_cfg.mem_block_symbols = 64;
    tx_cfg.trans_queue_depth = 4;
    ESP_ERROR_CHECK(rmt_new_tx_channel(&tx_cfg, &chan_));

    // WS2812 bit timings at 10 MHz (1 tick = 100 ns):
    //   Bit 0: 0.3 us HIGH (3), 0.9 us LOW (9)
    //   Bit 1: 0.9 us HIGH (9), 0.3 us LOW (3)
    rmt_bytes_encoder_config_t enc_cfg = {};
    enc_cfg.bit0.level0 = 1;
    enc_cfg.bit0.duration0 = 3;
    enc_cfg.bit0.level1 = 0;
    enc_cfg.bit0.duration1 = 9;
    enc_cfg.bit1.level0 = 1;
    enc_cfg.bit1.duration0 = 9;
    enc_cfg.bit1.level1 = 0;
    enc_cfg.bit1.duration1 = 3;
    enc_cfg.flags.msb_first = 1;
    ESP_ERROR_CHECK(rmt_new_bytes_encoder(&enc_cfg, &encoder_));

    ESP_ERROR_CHECK(rmt_enable(chan_));
    ESP_LOGI(TAG, "WS2812 RGB LED ready (pwr=GPIO%d, data=GPIO%d)",
             static_cast<int>(board::kRgbPowerPin), static_cast<int>(board::kRgbDataPin));
    return off();
}

esp_err_t RgbLed::set_rgb(uint8_t r, uint8_t g, uint8_t b) {
    if (!chan_ || !encoder_) return ESP_ERR_INVALID_STATE;

    uint8_t payload[3];
    if constexpr (board::kRgbOrder == board::RgbOrder::RGB) {
        payload[0] = r;
        payload[1] = g;
        payload[2] = b;
    } else {
        payload[0] = g;
        payload[1] = r;
        payload[2] = b;
    }

    rmt_transmit_config_t tx_cfg = {};
    tx_cfg.loop_count = 0;
    tx_cfg.flags.eot_level = 0;

    esp_err_t err = rmt_transmit(chan_, encoder_, payload, sizeof(payload), &tx_cfg);
    if (err == ESP_OK) {
        err = rmt_tx_wait_all_done(chan_, pdMS_TO_TICKS(50));
    }
    return err;
}

}  // namespace hal
