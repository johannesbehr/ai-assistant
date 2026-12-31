#pragma once

/*
 * Hardware configuration derived from the user's working ESP-ADF project.
 *
 * sdkconfig:
 *   CONFIG_AI_THINKER_ESP32_A1S_ES8388_VARIANT_5=y
 *   CONFIG_AI_THINKER_ESP32_A1S_ES8388_BUTTON_KEY_GPIO=y
 *
 * Pin mapping is taken from Espressif's Ai-Thinker A1S board component,
 * variant 5. Keep this in sync with the sdkconfig used by the known-good
 * ESP-ADF project.
 */

namespace board_config {

constexpr char BOARD_NAME[] = "Ai-Thinker ESP32-Audio-Kit V2.2";
constexpr char MODULE_NAME[] = "ESP32-A1S";
constexpr char CODEC_NAME[] = "ES8388 (variant 5)";

constexpr int I2C_SDA = 33;
constexpr int I2C_SCL = 32;

constexpr int I2S_MCLK = 0;
constexpr int I2S_BCLK = 27;
constexpr int I2S_WS = 25;
constexpr int I2S_DOUT = 26;
constexpr int I2S_DIN = 35;

constexpr int AUDIO_AMP_ENABLE = 21;

} // namespace board_config
