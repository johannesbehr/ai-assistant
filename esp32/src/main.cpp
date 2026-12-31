#include <Arduino.h>
#include <math.h>

#include "AudioKitHAL.h"
#include "board_config.h"

namespace {
constexpr uint32_t TONE_FREQUENCY_HZ = 440;
constexpr uint32_t SAMPLE_RATE_HZ = 44100;
constexpr size_t FRAMES_PER_BUFFER = 256;
constexpr int16_t TONE_AMPLITUDE = 10000;
constexpr uint8_t CODEC_VOLUME_PERCENT = 50;
constexpr uint32_t TONE_DURATION_MS = 700;
constexpr uint32_t PAUSE_DURATION_MS = 1300;

AudioKit audioKit;
int16_t audioBuffer[FRAMES_PER_BUFFER * 2]; // stereo: left + right
double phase = 0.0;
bool writeStatusReported = false;

bool initializeAudio() {
    auto config = audioKit.defaultConfig(AudioOutput);
    config.sample_rate = AUDIO_HAL_44K_SAMPLES;
    config.bits_per_sample = AUDIO_HAL_BIT_LENGTH_16BITS;
    config.dac_output = AUDIO_HAL_DAC_OUTPUT_ALL;
    config.sd_active = false;

    Serial.println("Initializing ES8388 AudioKit...");
    if (!audioKit.begin(config)) {
        Serial.println("ERROR: AudioKit initialization failed.");
        return false;
    }

    // The AudioKit HAL writes the PA enable level, but does not always
    // configure the GPIO as an output when headphone detection is disabled.
    // Configure the board's known PA pin explicitly and enable the amplifier.
    pinMode(board_config::AUDIO_AMP_ENABLE, OUTPUT);
    digitalWrite(board_config::AUDIO_AMP_ENABLE, HIGH);
    audioKit.setSpeakerActive(true);

    const int driverPaPin = audioKit.pinPaEnable();
    Serial.printf("Amplifier: GPIO%d forced HIGH; AudioKit driver reports GPIO%d\n",
                  board_config::AUDIO_AMP_ENABLE, driverPaPin);

    if (!audioKit.setVolume(CODEC_VOLUME_PERCENT)) {
        Serial.println("WARNING: Codec volume setting failed.");
    }

    Serial.printf("Audio ready: %lu Hz, %u Hz test tone, volume %u%%\n",
                  static_cast<unsigned long>(SAMPLE_RATE_HZ),
                  TONE_FREQUENCY_HZ,
                  CODEC_VOLUME_PERCENT);
    return true;
}

void writeToneBuffer() {
    constexpr double FULL_CIRCLE = 6.28318530717958647692;
    const double phaseStep = FULL_CIRCLE * TONE_FREQUENCY_HZ / SAMPLE_RATE_HZ;

    for (size_t frame = 0; frame < FRAMES_PER_BUFFER; ++frame) {
        const int16_t sample = static_cast<int16_t>(sin(phase) * TONE_AMPLITUDE);
        audioBuffer[frame * 2] = sample;
        audioBuffer[frame * 2 + 1] = sample;

        phase += phaseStep;
        if (phase >= FULL_CIRCLE) {
            phase -= FULL_CIRCLE;
        }
    }

    const size_t bytesWritten = audioKit.write(audioBuffer, sizeof(audioBuffer));
    if (!writeStatusReported) {
        Serial.printf("I2S: wrote %u of %u bytes\n",
                      static_cast<unsigned>(bytesWritten),
                      static_cast<unsigned>(sizeof(audioBuffer)));
        writeStatusReported = true;
    } else if (bytesWritten != sizeof(audioBuffer)) {
        Serial.printf("WARNING: I2S wrote only %u of %u bytes\n",
                      static_cast<unsigned>(bytesWritten),
                      static_cast<unsigned>(sizeof(audioBuffer)));
    }
}

void playToneFor(uint32_t durationMs) {
    const uint32_t startedAt = millis();
    while (millis() - startedAt < durationMs) {
        writeToneBuffer();
    }
}
} // namespace

void setup() {
    Serial.begin(115200);
    delay(500);

    Serial.println();
    Serial.println("========================================");
    Serial.println("AI Voice Assistant - ESP32 Audio Test");
    Serial.printf("Board: %s\n", board_config::BOARD_NAME);
    Serial.printf("Codec: %s\n", board_config::CODEC_NAME);
    Serial.printf("I2C: SDA=%d, SCL=%d\n",
                  board_config::I2C_SDA, board_config::I2C_SCL);
    Serial.printf("I2S: BCLK=%d, WS=%d, DOUT=%d, DIN=%d, MCLK=%d\n",
                  board_config::I2S_BCLK, board_config::I2S_WS,
                  board_config::I2S_DOUT, board_config::I2S_DIN,
                  board_config::I2S_MCLK);
    Serial.println("========================================");

    if (!initializeAudio()) {
        Serial.println("Audio test halted. Check the serial log.");
        while (true) {
            delay(1000);
        }
    }
}

void loop() {
    Serial.println("Playing 440 Hz test tone...");
    playToneFor(TONE_DURATION_MS);
    Serial.println("Pause.");
    delay(PAUSE_DURATION_MS);
}
