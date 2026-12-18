#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "driver/rmt_tx.h"

namespace hal {

class RgbLed {
public:
    esp_err_t init();
    esp_err_t set_rgb(uint8_t r, uint8_t g, uint8_t b);
    esp_err_t off() { return set_rgb(0, 0, 0); }

private:
    rmt_channel_handle_t chan_ = nullptr;
    rmt_encoder_handle_t encoder_ = nullptr;
};

}  // namespace hal
