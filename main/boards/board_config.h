#pragma once

#include <stdint.h>
#include "sdkconfig.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"

namespace board {

enum class DisplayController : uint8_t {
    ST7789 = 0,
    GC9107 = 1,
};

enum class RgbOrder : uint8_t {
    RGB = 0,
    GRB = 1,
};

// ============================================================================
// Board Revision Definitions
// ============================================================================

#if defined(CONFIG_BLEINSPECTOR_BOARD_LOLIN_S3_MINI_PRO_V1_1)

inline constexpr const char* kBoardName = "LOLIN S3 Mini Pro";
inline constexpr const char* kBoardRev  = "v1.1.0";

// TFT SPI (GC9107 — proven 130x129 zero-offset window, zero slant / artifacts)
inline constexpr DisplayController kDisplayController = DisplayController::GC9107;
inline constexpr spi_host_device_t kSpiHost           = SPI2_HOST;
inline constexpr gpio_num_t kTftSckPin                = GPIO_NUM_40;
inline constexpr gpio_num_t kTftMosiPin               = GPIO_NUM_38;
inline constexpr gpio_num_t kTftMisoPin               = GPIO_NUM_39;
inline constexpr gpio_num_t kTftCsPin                 = GPIO_NUM_35;
inline constexpr gpio_num_t kTftDcPin                 = GPIO_NUM_36;
inline constexpr gpio_num_t kTftRstPin                = GPIO_NUM_34;
inline constexpr gpio_num_t kTftBlPin                 = GPIO_NUM_33;
inline constexpr int        kTftSpiClockHz            = 20 * 1000 * 1000;
inline constexpr uint16_t   kPanelWidth               = 130;
inline constexpr uint16_t   kPanelHeight              = 129;
inline constexpr uint16_t   kPanelOffsetX             = 0;
inline constexpr uint16_t   kPanelOffsetY             = 0;
inline constexpr uint16_t   kBlitOffsetX              = 2;  // Visible 128x128 glass starts at (2,1) inside 130x129 GRAM
inline constexpr uint16_t   kBlitOffsetY              = 1;
inline constexpr uint8_t    kPanelMadctl              = 0x08;  // BGR, 0 deg
inline constexpr bool       kPanelInvertColors        = true;

// Physical buttons (when rotated -90 deg: right edge Top -> Mid -> Bot)
inline constexpr gpio_num_t kBtnTopPin    = GPIO_NUM_48;
inline constexpr gpio_num_t kBtnMidPin    = GPIO_NUM_47;
inline constexpr gpio_num_t kBtnBotPin    = GPIO_NUM_0;
inline constexpr bool       kBtnActiveLow = true;

// WS2812 RGB LED (GPIO7 = power rail enable HIGH, GPIO8 = data, RGB order)
inline constexpr gpio_num_t kRgbPowerPin = GPIO_NUM_7;
inline constexpr gpio_num_t kRgbDataPin  = GPIO_NUM_8;
inline constexpr RgbOrder   kRgbOrder    = RgbOrder::RGB;

// Battery monitoring (not populated on LOLIN S3 Mini Pro)
inline constexpr bool       kHasBatteryAdc = false;
inline constexpr gpio_num_t kBatteryAdcPin = GPIO_NUM_NC;

#elif defined(CONFIG_BLEINSPECTOR_BOARD_LOLIN_S3_MINI_PRO_V1_0)

inline constexpr const char* kBoardName = "LOLIN S3 Mini Pro";
inline constexpr const char* kBoardRev  = "v1.0.0";

// TFT SPI (ST7789 — 128x128 with 2,1 offsets)
inline constexpr DisplayController kDisplayController = DisplayController::ST7789;
inline constexpr spi_host_device_t kSpiHost           = SPI2_HOST;
inline constexpr gpio_num_t kTftSckPin                = GPIO_NUM_40;
inline constexpr gpio_num_t kTftMosiPin               = GPIO_NUM_38;
inline constexpr gpio_num_t kTftMisoPin               = GPIO_NUM_39;
inline constexpr gpio_num_t kTftCsPin                 = GPIO_NUM_35;
inline constexpr gpio_num_t kTftDcPin                 = GPIO_NUM_36;
inline constexpr gpio_num_t kTftRstPin                = GPIO_NUM_34;
inline constexpr gpio_num_t kTftBlPin                 = GPIO_NUM_33;
inline constexpr int        kTftSpiClockHz            = 20 * 1000 * 1000;
inline constexpr uint16_t   kPanelWidth               = 128;
inline constexpr uint16_t   kPanelHeight              = 128;
inline constexpr uint16_t   kPanelOffsetX             = 2;
inline constexpr uint16_t   kPanelOffsetY             = 1;
inline constexpr uint16_t   kBlitOffsetX              = 0;
inline constexpr uint16_t   kBlitOffsetY              = 0;
inline constexpr uint8_t    kPanelMadctl              = 0x08;  // BGR, 0 deg
inline constexpr bool       kPanelInvertColors        = true;

// Physical buttons
inline constexpr gpio_num_t kBtnTopPin    = GPIO_NUM_48;
inline constexpr gpio_num_t kBtnMidPin    = GPIO_NUM_47;
inline constexpr gpio_num_t kBtnBotPin    = GPIO_NUM_0;
inline constexpr bool       kBtnActiveLow = true;

// WS2812 RGB LED
inline constexpr gpio_num_t kRgbPowerPin = GPIO_NUM_7;
inline constexpr gpio_num_t kRgbDataPin  = GPIO_NUM_8;
inline constexpr RgbOrder   kRgbOrder    = RgbOrder::RGB;

// Battery monitoring
inline constexpr bool       kHasBatteryAdc = false;
inline constexpr gpio_num_t kBatteryAdcPin = GPIO_NUM_NC;

#else  // CONFIG_BLEINSPECTOR_BOARD_CUSTOM_V1 (template for future custom PCB)

inline constexpr const char* kBoardName = "BLEInspector Custom";
inline constexpr const char* kBoardRev  = "custom-v1";

inline constexpr DisplayController kDisplayController = DisplayController::ST7789;
inline constexpr spi_host_device_t kSpiHost           = SPI2_HOST;
inline constexpr gpio_num_t kTftSckPin                = GPIO_NUM_40;
inline constexpr gpio_num_t kTftMosiPin               = GPIO_NUM_38;
inline constexpr gpio_num_t kTftMisoPin               = GPIO_NUM_39;
inline constexpr gpio_num_t kTftCsPin                 = GPIO_NUM_35;
inline constexpr gpio_num_t kTftDcPin                 = GPIO_NUM_36;
inline constexpr gpio_num_t kTftRstPin                = GPIO_NUM_34;
inline constexpr gpio_num_t kTftBlPin                 = GPIO_NUM_33;
inline constexpr int        kTftSpiClockHz            = 20 * 1000 * 1000;
inline constexpr uint16_t   kPanelWidth               = 128;
inline constexpr uint16_t   kPanelHeight              = 128;
inline constexpr uint16_t   kPanelOffsetX             = 0;
inline constexpr uint16_t   kPanelOffsetY             = 0;
inline constexpr uint16_t   kBlitOffsetX              = 0;
inline constexpr uint16_t   kBlitOffsetY              = 0;
inline constexpr uint8_t    kPanelMadctl              = 0x00;
inline constexpr bool       kPanelInvertColors        = true;

inline constexpr gpio_num_t kBtnTopPin    = GPIO_NUM_48;
inline constexpr gpio_num_t kBtnMidPin    = GPIO_NUM_47;
inline constexpr gpio_num_t kBtnBotPin    = GPIO_NUM_0;
inline constexpr bool       kBtnActiveLow = true;

inline constexpr gpio_num_t kRgbPowerPin = GPIO_NUM_7;
inline constexpr gpio_num_t kRgbDataPin  = GPIO_NUM_8;
inline constexpr RgbOrder   kRgbOrder    = RgbOrder::RGB;

inline constexpr bool       kHasBatteryAdc = false;
inline constexpr gpio_num_t kBatteryAdcPin = GPIO_NUM_NC;

#endif

// Logical UI canvas size (128x128 square regardless of 130x129 GC9107 overdraw margin)
inline constexpr uint16_t kCanvasWidth  = 128;
inline constexpr uint16_t kCanvasHeight = 128;

}  // namespace board
