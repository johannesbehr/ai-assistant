#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp32-hal-psram.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <mbedtls/base64.h>

#include "secrets.h"

#include "AudioKitHAL.h"
#include "board_config.h"

namespace {
constexpr uint32_t SAMPLE_RATE_HZ = 16000;
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 20000;
constexpr uint32_t API_TIMEOUT_MS = 10000;
constexpr uint32_t MAX_RECORDING_SECONDS = 30;
constexpr size_t MAX_RECORDING_SAMPLES =
    SAMPLE_RATE_HZ * MAX_RECORDING_SECONDS;
constexpr size_t I2S_FRAMES_PER_BUFFER = 256;
constexpr size_t I2S_BUFFER_SAMPLES = I2S_FRAMES_PER_BUFFER * 2;
constexpr uint8_t INITIAL_VOLUME_PERCENT = 90;
constexpr uint8_t VOLUME_STEP_PERCENT = 5;

// Verified on the Ai-Thinker ESP32-Audio-Kit V2.2, variant 5.
// All buttons are active-low. GPIO36 has no internal pull-up.
constexpr uint8_t KEY_REC = 36;    // KEY1
constexpr uint8_t KEY_MODE = 13;   // KEY2 (reserved)
constexpr uint8_t KEY_SET = 19;    // KEY3 (reserved)
constexpr uint8_t KEY_PLAY = 23;   // KEY4
constexpr uint8_t KEY_VOLUME_DOWN = 18; // KEY5
constexpr uint8_t KEY_VOLUME_UP = 5;    // KEY6

AudioKit audioKit;
int16_t* recording = nullptr; // Allocated in external PSRAM
int16_t inputBuffer[I2S_BUFFER_SAMPLES];
int16_t outputBuffer[I2S_BUFFER_SAMPLES];
size_t recordedSamples = 0;
bool hasRecording = false;
uint8_t currentVolume = INITIAL_VOLUME_PERCENT;

bool initializeWiFi() {
    Serial.println();
    Serial.println("Connecting to Wi-Fi...");
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    const uint32_t startedAt = millis();
    while (WiFi.status() != WL_CONNECTED &&
           static_cast<uint32_t>(millis() - startedAt) < WIFI_CONNECT_TIMEOUT_MS) {
        delay(250);
        Serial.print(".");
    }
    Serial.println();

    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("WARNING: Wi-Fi connection failed. Audio test will continue offline.");
        return false;
    }

    Serial.println("Wi-Fi connected.");
    Serial.print("SSID: ");
    Serial.println(WiFi.SSID());
    Serial.print("IP address: ");
    Serial.println(WiFi.localIP());
    Serial.printf("Signal strength: %d dBm\n", WiFi.RSSI());
    return true;
}

bool testAssistantGateway() {
    Serial.println();
    Serial.println("Testing AI Assistant gateway...");

    WiFiClientSecure client;
    // Temporary first-connection test: TLS encryption is used, but the
    // server certificate is not yet verified. We will add the CA certificate
    // once the network path and authentication are confirmed.
    client.setInsecure();

    HTTPClient http;
    const String url = String(ASSISTANT_BASE_URL) + "/api/config";
    if (!http.begin(client, url)) {
        Serial.println("ERROR: Could not initialize HTTPS connection.");
        return false;
    }

    http.setTimeout(API_TIMEOUT_MS);

    const String credentials = String(ASSISTANT_USER) + ":" + String(ASSISTANT_PASSWORD);
    unsigned char encoded[256];
    size_t encodedLength = 0;
    const int encodeResult = mbedtls_base64_encode(
        encoded, sizeof(encoded), &encodedLength,
        reinterpret_cast<const unsigned char*>(credentials.c_str()),
        credentials.length());

    if (encodeResult != 0) {
        Serial.printf("ERROR: Could not encode HTTP credentials (%d).\\n", encodeResult);
        http.end();
        return false;
    }

    encoded[encodedLength] = '\\0';
    http.addHeader("Authorization", "Basic " + String(reinterpret_cast<char*>(encoded)));

    const int status = http.GET();
    if (status == HTTP_CODE_OK) {
        Serial.println("AI Assistant gateway: authenticated connection successful.");
        Serial.println("Gateway response:");
        Serial.println(http.getString());
        http.end();
        return true;
    }

    Serial.printf("AI Assistant gateway returned HTTP %d\\n", status);
    if (status > 0) {
        Serial.println(http.getString());
    } else {
        Serial.printf("HTTPS error: %s\\n", http.errorToString(status).c_str());
    }
    http.end();
    return false;
}

bool initializeAudio() {
    auto config = audioKit.defaultConfig(AudioInputOutput);
    config.sample_rate = AUDIO_HAL_16K_SAMPLES;
    config.bits_per_sample = AUDIO_HAL_BIT_LENGTH_16BITS;
    config.adc_input = AUDIO_HAL_ADC_INPUT_LINE1;
    config.dac_output = AUDIO_HAL_DAC_OUTPUT_ALL;
    config.sd_active = false;

    Serial.println("Checking external PSRAM...");
    if (!psramFound()) {
        Serial.println("ERROR: No PSRAM detected. Check the module and PlatformIO configuration.");
        return false;
    }

    const size_t recordingBytes = MAX_RECORDING_SAMPLES * sizeof(int16_t);
    recording = static_cast<int16_t*>(
        heap_caps_malloc(recordingBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (recording == nullptr) {
        Serial.printf("ERROR: Could not allocate %u bytes in PSRAM. Free PSRAM: %u bytes\n",
                      static_cast<unsigned>(recordingBytes),
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
        return false;
    }

    Serial.printf("PSRAM detected: %u bytes total, %u bytes free\n",
                  static_cast<unsigned>(ESP.getPsramSize()),
                  static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    Serial.printf("Recording buffer: %u bytes allocated in PSRAM\n",
                  static_cast<unsigned>(recordingBytes));

    Serial.println("Initializing ES8388 for microphone + speaker...");
    if (!audioKit.begin(config)) {
        Serial.println("ERROR: AudioKit initialization failed.");
        return false;
    }

    pinMode(board_config::AUDIO_AMP_ENABLE, OUTPUT);
    digitalWrite(board_config::AUDIO_AMP_ENABLE, HIGH);
    audioKit.setSpeakerActive(true);

    if (!audioKit.setVolume(currentVolume)) {
        Serial.println("WARNING: Codec volume setting failed.");
    }

    // Increase the ES8388 microphone preamplifier gain.
    // 18 dB is a strong first step while leaving 6 dB headroom
    // below the codec's maximum setting of 24 dB.
    if (es8388_set_mic_gain(MIC_GAIN_21DB) != ESP_OK) {
        Serial.println("WARNING: Could not set microphone gain.");
    } else {
        Serial.println("Microphone preamp gain: +21 dB");
    }

    pinMode(KEY_REC, INPUT);
    pinMode(KEY_PLAY, INPUT_PULLUP);
    pinMode(KEY_VOLUME_DOWN, INPUT_PULLUP);
    pinMode(KEY_VOLUME_UP, INPUT_PULLUP);
    pinMode(KEY_MODE, INPUT_PULLUP);
    pinMode(KEY_SET, INPUT_PULLUP);

    Serial.printf("Audio ready: %lu Hz, volume %u%%\n",
                  static_cast<unsigned long>(SAMPLE_RATE_HZ), currentVolume);
    Serial.printf("REC=GPIO%u, PLAY=GPIO%u, VOL-=GPIO%u, VOL+=GPIO%u\n",
                  KEY_REC, KEY_PLAY, KEY_VOLUME_DOWN, KEY_VOLUME_UP);
    Serial.println("Hold KEY1/REC to record (max. 30 seconds). Press KEY4/PLAY to listen.");
    Serial.println("KEY5 lowers and KEY6 raises the volume.");
    return true;
}

void changeVolume(int direction) {
    const int next = static_cast<int>(currentVolume) +
                     direction * static_cast<int>(VOLUME_STEP_PERCENT);
    currentVolume = static_cast<uint8_t>(constrain(next, 0, 100));
    if (audioKit.setVolume(currentVolume)) {
        Serial.printf("Volume: %u%%\n", currentVolume);
    } else {
        Serial.println("WARNING: Could not change codec volume.");
    }
}

void recordWhilePressed() {
    recordedSamples = 0;
    hasRecording = false;

    Serial.println("Recording...");
    while (digitalRead(KEY_REC) == LOW &&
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
        Serial.println("Maximum recording length reached; release KEY1/REC.");
        while (digitalRead(KEY_REC) == LOW) {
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
        Serial.println("No recording yet. Hold KEY1/REC first.");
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

    const bool wifiConnected = initializeWiFi();
    if (wifiConnected) {
        testAssistantGateway();
    }

    if (!initializeAudio()) {
        Serial.println("Parrot test halted. Check the serial log.");
        while (true) {
            delay(1000);
        }
    }
}

void loop() {
    if (digitalRead(KEY_REC) == LOW) {
        delay(25);
        if (digitalRead(KEY_REC) == LOW) {
            recordWhilePressed();
            delay(150);
            return;
        }
    }

    if (digitalRead(KEY_PLAY) == LOW) {
        delay(25);
        if (digitalRead(KEY_PLAY) == LOW) {
            playRecording();
            while (digitalRead(KEY_PLAY) == LOW) {
                delay(10);
            }
            delay(100);
        }
    }

    if (digitalRead(KEY_VOLUME_DOWN) == LOW) {
        delay(25);
        if (digitalRead(KEY_VOLUME_DOWN) == LOW) {
            changeVolume(-1);
            while (digitalRead(KEY_VOLUME_DOWN) == LOW) {
                delay(10);
            }
            delay(40);
        }
    }

    if (digitalRead(KEY_VOLUME_UP) == LOW) {
        delay(25);
        if (digitalRead(KEY_VOLUME_UP) == LOW) {
            changeVolume(1);
            while (digitalRead(KEY_VOLUME_UP) == LOW) {
                delay(10);
            }
            delay(40);
        }
    }

    delay(10);
}
