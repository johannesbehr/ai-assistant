#include <Arduino.h>

// Ai-Thinker ESP32-Audio-Kit V2.2 (ESP32-A1S, ES8388), AUDIOKIT_BOARD=5
// Button diagnostic: KEY1..KEY6 are wired active-low.
namespace {
struct Key {
    const char* name;
    uint8_t pin;
    bool externalPullup;
    bool lastRawHigh;
    bool stableHigh;
    uint32_t changedAt;
};

Key keys[] = {
    {"KEY1 / REC",    36, true,  true, true,  0},
    {"KEY2 / MODE",   13, false, true, true,  0},
    {"KEY3 / SET",    19, false, true, true,  0},
    {"KEY4 / PLAY",   23, false, true, true,  0},
    {"KEY5 / VOL-",   18, false, true, true,  0},
    {"KEY6 / VOL+",    5, false, true, true,  0},
};
constexpr size_t KEY_COUNT = sizeof(keys) / sizeof(keys[0]);
constexpr uint32_t DEBOUNCE_MS = 35;
constexpr uint32_t STATUS_INTERVAL_MS = 2000;
uint32_t lastStatusAt = 0;

void printStates(const char* prefix) {
    Serial.print(prefix);
    for (size_t i = 0; i < KEY_COUNT; ++i) {
        Serial.printf(" %s=GPIO%u:%s",
                      keys[i].name,
                      keys[i].pin,
                      digitalRead(keys[i].pin) == LOW ? "LOW" : "HIGH");
    }
    Serial.println();
}
} // namespace

void setup() {
    Serial.begin(115200);
    delay(500);

    Serial.println();
    Serial.println("==============================================");
    Serial.println("ESP32-Audio-Kit V2.2 - Button diagnostic");
    Serial.println("KEY1=GPIO36  KEY2=GPIO13  KEY3=GPIO19");
    Serial.println("KEY4=GPIO23  KEY5=GPIO18  KEY6=GPIO5");
    Serial.println("Buttons are expected to be active LOW.");
    Serial.println("==============================================");

    for (size_t i = 0; i < KEY_COUNT; ++i) {
        // GPIO36 is input-only and has no internal pull-up.
        pinMode(keys[i].pin, keys[i].externalPullup ? INPUT : INPUT_PULLUP);
        const bool high = digitalRead(keys[i].pin) == HIGH;
        keys[i].lastRawHigh = high;
        keys[i].stableHigh = high;
        keys[i].changedAt = millis();
    }

    printStates("Initial levels:");
    Serial.println("Press and release each of the six KEY buttons.");
    Serial.println("Events will be printed below; status is repeated every 2 seconds.");
    lastStatusAt = millis();
}

void loop() {
    const uint32_t now = millis();

    for (size_t i = 0; i < KEY_COUNT; ++i) {
        const bool rawHigh = digitalRead(keys[i].pin) == HIGH;

        if (rawHigh != keys[i].lastRawHigh) {
            keys[i].lastRawHigh = rawHigh;
            keys[i].changedAt = now;
        }

        if (rawHigh != keys[i].stableHigh &&
            static_cast<uint32_t>(now - keys[i].changedAt) >= DEBOUNCE_MS) {
            keys[i].stableHigh = rawHigh;
            Serial.printf("%s: %s (GPIO%u is %s)\n",
                          keys[i].name,
                          rawHigh ? "RELEASED" : "PRESSED",
                          keys[i].pin,
                          rawHigh ? "HIGH" : "LOW");
        }
    }

    if (static_cast<uint32_t>(now - lastStatusAt) >= STATUS_INTERVAL_MS) {
        printStates("Current levels:");
        lastStatusAt = now;
    }

    delay(5);
}
