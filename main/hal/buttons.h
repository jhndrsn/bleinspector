#pragma once

#include <stdint.h>
#include "esp_err.h"

namespace hal {

enum class ButtonId : uint8_t {
    TOP = 0,  // GPIO48 (Top-right when rotated -90°)
    MID = 1,  // GPIO47 (Mid-right)
    BOT = 2,  // GPIO0  (Bot-right)
};

enum class ButtonAction : uint8_t {
    NONE        = 0,
    SHORT_PRESS = 1,
    LONG_PRESS  = 2,
};

struct ButtonEvent {
    ButtonId id = ButtonId::TOP;
    ButtonAction action = ButtonAction::NONE;
};

class Buttons {
public:
    static constexpr uint32_t kDebounceMs  = 30;
    static constexpr uint32_t kLongPressMs = 550;

    esp_err_t init();

    // Call periodically (e.g. every 10 ms); returns true if an event occurred
    bool poll(ButtonEvent& out_ev);

    // Current debounced pressed state
    bool is_pressed(ButtonId id) const;

private:
    struct State {
        bool raw_pressed = false;
        bool stable_pressed = false;
        bool long_fired = false;
        int64_t last_change_ms = 0;
        int64_t pressed_since_ms = 0;
    };

    bool read_raw(ButtonId id) const;
    State states_[3] = {};
};

}  // namespace hal
