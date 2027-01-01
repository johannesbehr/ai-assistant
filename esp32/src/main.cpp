#include <Arduino.h>
#include <math.h>

#include "AudioKitHAL.h"
#include "board_config.h"

namespace {
constexpr uint32_t SAMPLE_RATE_HZ = 16000;
constexpr size_t BUFFER_BYTES = 1024;
constexpr uint8_t CODEC_VOLUME_PERCENT = 90;

AudioKit audioKit;
int16_t audioBuffer[BUFFER_BYTES / sizeof(int16_t)];

bool initializeAudio() {
    auto config = audioKit.defaultConfig(AudioInput);
    config.sample_rate = AUDIO_HAL_16K_SAMPLES;
    config.bits_per_sample = AUDIO_HAL_BIT_LENGTH_16BITS;
    config.adc_input = AUDIO_HAL_ADC_INPUT_LINE1; // onboard microphone input
    config.dac_output = AUDIO_HAL_DAC_OUTPUT_LINE1; // keep speaker amplifier inactive
    config.sd_active = false;

    Serial.println("Initializing ES8388 microphone input...");
    if (!audioKit.begin(config)) {
        Serial.println("ERROR: AudioKit initialization failed.");
        return false;
    }

    if (!audioKit.setVolume(CODEC_VOLUME_PERCENT)) {
        Serial.println("WARNING: Codec input gain/volume setting failed.");
    }

    Serial.printf("Microphone ready: %lu Hz, 16-bit stereo, ADC LINE1\n",
                  static_cast<unsigned long>(SAMPLE_RATE_HZ));
    Serial.println("Speak or tap near the onboard microphones.");
    return true;
}

void readAndReportAudio() {
    const size_t bytesRead = audioKit.read(audioBuffer, sizeof(audioBuffer));
    if (bytesRead == 0) {
        Serial.println("WARNING: I2S read returned 0 bytes.");
        return;
    }

    const size_t sampleCount = bytesRead / sizeof(int16_t);
    int32_t peak = 0;
    int64_t sumSquares = 0;

    for (size_t i = 0; i < sampleCount; ++i) {
        const int32_t sample = audioBuffer[i];
        const int32_t magnitude = sample < 0 ? -sample : sample;
        if (magnitude > peak) {
            peak = magnitude;
        }
        sumSquares += static_cast<int64_t>(sample) * sample;
    }

    const double rms = sqrt(static_cast<double>(sumSquares) / sampleCount);
    Serial.printf("Mic: %u bytes | Peak: %ld | RMS: %.1f\n",
                  static_cast<unsigned>(bytesRead),
                  static_cast<long>(peak),
                  rms);
}
} // namespace

void setup() {
    Serial.begin(115200);
    delay(500);

    Serial.println();
    Serial.println("========================================");
    Serial.println("AI Voice Assistant - ESP32 Microphone Test");
    Serial.printf("Board: %s\n", board_config::BOARD_NAME);
    Serial.printf("Codec: %s\n", board_config::CODEC_NAME);
    Serial.printf("I2C: SDA=%d, SCL=%d\n",
                  board_config::I2C_SDA, board_config::I2C_SCL);
    Serial.printf("I2S: BCLK=%d, WS=%d, DIN=%d, MCLK=%d\n",
                  board_config::I2S_BCLK, board_config::I2S_WS,
                  board_config::I2S_DIN, board_config::I2S_MCLK);
    Serial.println("========================================");

    if (!initializeAudio()) {
        Serial.println("Microphone test halted. Check the serial log.");
        while (true) {
            delay(1000);
        }
    }
}

void loop() {
    readAndReportAudio();
}
