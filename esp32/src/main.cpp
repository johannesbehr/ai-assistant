#include <Arduino.h>

#include "board_config.h"

namespace {
constexpr uint32_t STATUS_INTERVAL_MS = 5000;
uint32_t lastStatusAt = 0;
} // namespace

void setup() {
    Serial.begin(115200);
    delay(500);

    Serial.println();
    Serial.println("========================================");
    Serial.println("AI Voice Assistant - ESP32 Firmware");
    Serial.printf("Board: %s\n", board_config::BOARD_NAME);
    Serial.printf("Module: %s\n", board_config::MODULE_NAME);
    Serial.printf("Chip model: %s\n", ESP.getChipModel());
    Serial.printf("Chip revision: %u\n", ESP.getChipRevision());
    Serial.printf("CPU frequency: %u MHz\n", ESP.getCpuFreqMHz());
    Serial.println("Serial bring-up successful.");
    Serial.println("Audio hardware is not initialized yet.");
    Serial.println("========================================");
}

void loop() {
    const uint32_t now = millis();

    if (now - lastStatusAt >= STATUS_INTERVAL_MS) {
        lastStatusAt = now;
        Serial.printf("ESP32 alive - uptime: %lu s\n",
                      static_cast<unsigned long>(now / 1000));
    }

    delay(10);
}
