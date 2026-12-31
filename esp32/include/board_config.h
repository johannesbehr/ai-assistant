#pragma once

/*
 * Hardware target:
 *   Ai-Thinker ESP32-Audio-Kit V2.2
 *   ESP32-A1S module
 *
 * Keep board-specific GPIO assignments here once verified against the
 * exact PCB revision and codec wiring. Do not copy pin maps from a
 * different ESP32-Audio-Kit revision without checking them.
 */

namespace board_config {

constexpr char BOARD_NAME[] = "Ai-Thinker ESP32-Audio-Kit V2.2";
constexpr char MODULE_NAME[] = "ESP32-A1S";

} // namespace board_config
