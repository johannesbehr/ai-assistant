#include <Arduino.h>
#include <math.h>

#include "AudioKitHAL.h"
#include "board_config.h"

namespace {
constexpr uint32_t SAMPLE_RATE_HZ = 16000;
constexpr uint32_t MAX_RECORDING_SECONDS = 5;
constexpr size_t MAX_RECORDING_SAMPLES =
    SAMPLE_RATE_HZ * MAX_RECORDING_SECONDS;
constexpr size_t I2S_FRAMES_PER_BUFFER = 256;
constexpr size_t I2S_BUFFER_SAMPLES = I2S_FRAMES_PER_BUFFER * 2;
constexpr uint8_t CODEC_VOLUME_PERCENT = 90;

// The AudioKit board definition maps REC to KEY1/GPIO36 and PLAY to KEY4/GPIO23.
AudioKit audioKit;
int16_t recording[MAX_RECORDING_SAMPLES];
int16_t inputBuffer[I2S_BUFFER_SAMPLES];
int16_t outputBuffer[I2S_BUFFER_SAMPLES];
size_t recordedSamples = 0;
bool hasRecording = false;

bool initializeAudio() {
    auto config = audioKit.defaultConfig(AudioInputOutput);
    config.sample_rate = AUDIO_HAL_16K_SAMPLES;
    config.bits_per_sample = AUDIO_HAL_BIT_LENGTH_16BITS;
    config.adc_input = AUDIO_HAL_ADC_INPUT_LINE1;
    config.dac_output = AUDIO_HAL_DAC_OUTPUT_ALL;
    config.sd_active = false;

    Serial.println("Initializing ES8388 for microphone + speaker...");
    if (!audioKit.begin(config)) {
        Serial.println("ERROR: AudioKit initialization failed.");
        return false;
    }

    pinMode(board_config::AUDIO_AMP_ENABLE, OUTPUT);
    digitalWrite(board_config::AUDIO_AMP_ENABLE, HIGH);
    audioKit.setSpeakerActive(true);

    if (!audioKit.setVolume(CODEC_VOLUME_PERCENT)) {
        Serial.println("WARNING: Codec volume setting failed.");
    }

    const int recPin = audioKit.pinInputRec();
    const int playPin = audioKit.pinInputPlay();
    if (recPin < 0 || playPin < 0) {
        Serial.printf("ERROR: Button pins unavailable (REC=%d, PLAY=%d).\n",
                      recPin, playPin);
        return false;
    }

    // The board buttons are wired active-low. GPIO36 has no internal pull-up;
    // the board's external button circuitry must provide the idle HIGH level.
    pinMode(recPin, INPUT);
    pinMode(playPin, INPUT);

    Serial.printf("Audio ready: %lu Hz, volume %u%%\n",
                  static_cast<unsigned long>(SAMPLE_RATE_HZ),
                  CODEC_VOLUME_PERCENT);
    Serial.printf("REC: GPIO%d (idle=%s), PLAY: GPIO%d (idle=%s)\n",
                  recPin, digitalRead(recPin) ? "HIGH" : "LOW",
                  playPin, digitalRead(playPin) ? "HIGH" : "LOW");
    Serial.println("Hold REC to record (max. 5 seconds); press PLAY to listen.");
    return true;
}

void recordWhilePressed() {
    recordedSamples = 0;
    hasRecording = false;

    Serial.println("Recording...");
    const int recPin = audioKit.pinInputRec();

    while (digitalRead(recPin) == LOW &&
           recordedSamples < MAX_RECORDING_SAMPLES) {
        const size_t bytesRead = audioKit.read(inputBuffer, sizeof(inputBuffer));
        const size_t framesRead = bytesRead / (2 * sizeof(int16_t));

        for (size_t frame = 0;
             frame < framesRead && recordedSamples < MAX_RECORDING_SAMPLES;
             ++frame) {
            const int32_t left = inputBuffer[frame * 2];
            const int32_t right = inputBuffer[frame * 2 + 1];
            recording[recordedSamples++] =
                static_cast<int16_t>((left + right) / 2);
        }
    }

    if (recordedSamples >= MAX_RECORDING_SAMPLES) {
        Serial.println("Maximum recording length reached; release REC.");
        while (digitalRead(recPin) == LOW) {
            delay(10);
        }
    }

    hasRecording = recordedSamples > 0;
    Serial.printf("Recording finished: %u samples (%.2f seconds)%s\n",
                  static_cast<unsigned>(recordedSamples),
                  static_cast<double>(recordedSamples) / SAMPLE_RATE_HZ,
                  recordedSamples >= MAX_RECORDING_SAMPLES ? " - buffer full" : "");
}

void playRecording() {
    if (!hasRecording || recordedSamples == 0) {
        Serial.println("No recording yet. Hold REC first.");
        return;
    }

    Serial.printf("Playing %.2f seconds...\n",
                  static_cast<double>(recordedSamples) / SAMPLE_RATE_HZ);

    size_t position = 0;
    while (position < recordedSamples) {
        const size_t frames =
            min(I2S_FRAMES_PER_BUFFER, recordedSamples - position);

        for (size_t frame = 0; frame < frames; ++frame) {
            const int16_t sample = recording[position + frame];
            outputBuffer[frame * 2] = sample;
            outputBuffer[frame * 2 + 1] = sample;
        }

        const size_t bytesToWrite = frames * 2 * sizeof(int16_t);
        const size_t bytesWritten = audioKit.write(outputBuffer, bytesToWrite);
        if (bytesWritten != bytesToWrite) {
            Serial.printf("WARNING: I2S wrote %u of %u bytes.\n",
                          static_cast<unsigned>(bytesWritten),
                          static_cast<unsigned>(bytesToWrite));
            break;
        }

        position += frames;
    }

    Serial.println("Playback finished.");
}
} // namespace

void setup() {
    Serial.begin(115200);
    delay(500);

    Serial.println();
    Serial.println("========================================");
    Serial.println("AI Voice Assistant - ESP32 Parrot Test");
    Serial.printf("Board: %s\n", board_config::BOARD_NAME);
    Serial.printf("Codec: %s\n", board_config::CODEC_NAME);
    Serial.println("========================================");

    if (!initializeAudio()) {
        Serial.println("Parrot test halted. Check the serial log.");
        while (true) {
            delay(1000);
        }
    }
}

void loop() {
    const int recPin = audioKit.pinInputRec();
    const int playPin = audioKit.pinInputPlay();

    if (digitalRead(recPin) == LOW) {
        delay(25); // simple button debounce
        if (digitalRead(recPin) == LOW) {
            recordWhilePressed();
            delay(150);
            return;
        }
    }

    if (digitalRead(playPin) == LOW) {
        delay(25); // simple button debounce
        if (digitalRead(playPin) == LOW) {
            playRecording();
            while (digitalRead(playPin) == LOW) {
                delay(10);
            }
            delay(100);
        }
    }

    delay(10);
}
