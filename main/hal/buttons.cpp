#include "hal/buttons.h"

#include "boards/board_config.h"
#include "driver/gpio.h"
#include "esp_timer.h"

namespace hal {

static gpio_num_t pin_for(ButtonId id) {
    switch (id) {
        case ButtonId::TOP: return board::kBtnTopPin;
        case ButtonId::MID: return board::kBtnMidPin;
        case ButtonId::BOT: return board::kBtnBotPin;
    }
    return board::kBtnTopPin;
}

esp_err_t Buttons::init() {
    gpio_config_t io_conf = {};
    io_conf.pin_bit_mask = (1ULL << board::kBtnTopPin) |
                           (1ULL << board::kBtnMidPin) |
                           (1ULL << board::kBtnBotPin);
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pull_up_en = board::kBtnActiveLow ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
    io_conf.pull_down_en = board::kBtnActiveLow ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE;
    io_conf.intr_type = GPIO_INTR_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&io_conf));

    const int64_t now_ms = esp_timer_get_time() / 1000;
    for (int i = 0; i < 3; ++i) {
        const bool pressed = read_raw(static_cast<ButtonId>(i));
        states_[i].raw_pressed = pressed;
        states_[i].stable_pressed = pressed;
        states_[i].long_fired = false;
        states_[i].last_change_ms = now_ms;
        states_[i].pressed_since_ms = pressed ? now_ms : 0;
    }
    return ESP_OK;
}

bool Buttons::read_raw(ButtonId id) const {
    const int level = gpio_get_level(pin_for(id));
    return board::kBtnActiveLow ? (level == 0) : (level != 0);
}

bool Buttons::is_pressed(ButtonId id) const {
    return states_[static_cast<uint8_t>(id)].stable_pressed;
}

bool Buttons::poll(ButtonEvent& out_ev) {
    const int64_t now_ms = esp_timer_get_time() / 1000;

    for (int i = 0; i < 3; ++i) {
        const ButtonId id = static_cast<ButtonId>(i);
        State& st = states_[i];
        const bool raw = read_raw(id);

        if (raw != st.raw_pressed) {
            st.raw_pressed = raw;
            st.last_change_ms = now_ms;
        }

        if ((now_ms - st.last_change_ms) >= kDebounceMs && raw != st.stable_pressed) {
            st.stable_pressed = raw;
            if (raw) {
                st.pressed_since_ms = now_ms;
                st.long_fired = false;
            } else {
                if (!st.long_fired) {
                    out_ev = {id, ButtonAction::SHORT_PRESS};
                    return true;
                }
            }
        }

        if (st.stable_pressed && !st.long_fired &&
            (now_ms - st.pressed_since_ms) >= kLongPressMs) {
            st.long_fired = true;
            out_ev = {id, ButtonAction::LONG_PRESS};
            return true;
        }
    }

    return false;
}

}  // namespace hal
