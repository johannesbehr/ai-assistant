#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp32-hal-psram.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <mbedtls/base64.h>
#include <cstring>

#include "secrets.h"

#include "AudioKitHAL.h"
#include "board_config.h"

namespace {
constexpr uint32_t SAMPLE_RATE_HZ = 16000;
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 20000;
constexpr uint32_t API_TIMEOUT_MS = 180000;
constexpr size_t WAV_HEADER_SIZE = 44;
constexpr size_t MAX_RESPONSE_AUDIO_BYTES = 2 * 1024 * 1024;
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
constexpr uint8_t LED_STATUS = 22; // LED4, active-low
constexpr uint8_t LED_ACTIVITY = 19; // LED5, active-low; KEY3 is unused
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
String conversationSessionId;

void setLeds(bool statusOn, bool activityOn) {
    digitalWrite(LED_STATUS, statusOn ? LOW : HIGH);
    digitalWrite(LED_ACTIVITY, activityOn ? LOW : HIGH);
}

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
        Serial.printf("ERROR: Could not encode HTTP credentials (%d).\n", encodeResult);
        http.end();
        return false;
    }

    encoded[encodedLength] = '\0';
    http.addHeader("Authorization", "Basic " + String(reinterpret_cast<char*>(encoded)));

    const int status = http.GET();
    if (status == HTTP_CODE_OK) {
        Serial.println("AI Assistant gateway: authenticated connection successful.");
        Serial.println("Gateway response:");
        Serial.println(http.getString());
        http.end();
        return true;
    }

    Serial.printf("AI Assistant gateway returned HTTP %d\n", status);
    if (status > 0) {
        Serial.println(http.getString());
    } else {
        Serial.printf("HTTPS error: %s\n", http.errorToString(status).c_str());
    }
    http.end();
    return false;
}


String makeAuthorizationHeader() {
    const String credentials = String(ASSISTANT_USER) + ":" + String(ASSISTANT_PASSWORD);
    unsigned char encoded[256];
    size_t encodedLength = 0;
    if (mbedtls_base64_encode(encoded, sizeof(encoded), &encodedLength,
            reinterpret_cast<const unsigned char*>(credentials.c_str()),
            credentials.length()) != 0) {
        return String();
    }
    encoded[encodedLength] = '\0';
    return "Basic " + String(reinterpret_cast<char*>(encoded));
}

void writeLe16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value);
    p[1] = static_cast<uint8_t>(value >> 8);
}

void writeLe32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value);
    p[1] = static_cast<uint8_t>(value >> 8);
    p[2] = static_cast<uint8_t>(value >> 16);
    p[3] = static_cast<uint8_t>(value >> 24);
}

uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t readLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

bool uploadRecordingAndPlayReply() {
    if (!hasRecording || recordedSamples == 0) {
        Serial.println("No recording to send.");
        return false;
    }

    Serial.println();
    Serial.println("Preparing WAV upload...");
    const char* boundary = "----ESP32VoiceAssistantBoundary7MA4YWxk";
    String sessionPart;
    if (conversationSessionId.length() > 0) {
        sessionPart = String("--") + boundary +
            "\r\nContent-Disposition: form-data; name=\"session_id\"\r\n\r\n" +
            conversationSessionId + "\r\n";
    }
    const String prefix = sessionPart + String("--") + boundary +
        "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"recording.wav\"\r\n"
        "Content-Type: audio/wav\r\n\r\n";
    const String suffix = String("\r\n--") + boundary + "--\r\n";
    const size_t pcmBytes = recordedSamples * sizeof(int16_t);
    const size_t wavBytes = WAV_HEADER_SIZE + pcmBytes;
    const size_t bodyBytes = prefix.length() + wavBytes + suffix.length();

    uint8_t* body = static_cast<uint8_t*>(
        heap_caps_malloc(bodyBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!body) {
        Serial.printf("ERROR: Could not allocate %u bytes for upload.\n",
                      static_cast<unsigned>(bodyBytes));
        return false;
    }

    size_t pos = 0;
    memcpy(body + pos, prefix.c_str(), prefix.length());
    pos += prefix.length();

    uint8_t* wav = body + pos;
    memcpy(wav, "RIFF", 4);
    writeLe32(wav + 4, static_cast<uint32_t>(36 + pcmBytes));
    memcpy(wav + 8, "WAVEfmt ", 8);
    writeLe32(wav + 16, 16);
    writeLe16(wav + 20, 1);
    writeLe16(wav + 22, 1);
    writeLe32(wav + 24, SAMPLE_RATE_HZ);
    writeLe32(wav + 28, SAMPLE_RATE_HZ * 2);
    writeLe16(wav + 32, 2);
    writeLe16(wav + 34, 16);
    memcpy(wav + 36, "data", 4);
    writeLe32(wav + 40, static_cast<uint32_t>(pcmBytes));
    memcpy(wav + WAV_HEADER_SIZE, recording, pcmBytes);
    pos += wavBytes;

    memcpy(body + pos, suffix.c_str(), suffix.length());

    WiFiClientSecure client;
    // Temporary until the server CA certificate is installed.
    client.setInsecure();

    HTTPClient http;
    const String url = String(ASSISTANT_BASE_URL) + "/voice";
    if (!http.begin(client, url)) {
        Serial.println("ERROR: Could not initialize voice upload.");
        heap_caps_free(body);
        return false;
    }

    http.setTimeout(API_TIMEOUT_MS);
    http.addHeader("Authorization", makeAuthorizationHeader());
    http.addHeader("Content-Type", String("multipart/form-data; boundary=") + boundary);
    http.addHeader("Accept", "audio/wav");
    const char* responseHeaderNames[] = {"X-Session-ID"};
    http.collectHeaders(responseHeaderNames, 1);

    setLeds(true, true); // Both LEDs: waiting for gateway / AI response
    Serial.printf("Uploading %.2f seconds (%u bytes)...\n",
                  static_cast<double>(recordedSamples) / SAMPLE_RATE_HZ,
                  static_cast<unsigned>(bodyBytes));
    const int status = http.POST(body, bodyBytes);
    heap_caps_free(body);

    if (status != HTTP_CODE_OK) {
        setLeds(false, false);
        Serial.printf("Voice endpoint returned HTTP %d\n", status);
        if (status > 0) {
            Serial.println(http.getString());
        } else {
            Serial.printf("HTTPS error: %s\n", http.errorToString(status).c_str());
        }
        http.end();
        return false;
    }

    const String returnedSessionId = http.header("X-Session-ID");
    if (returnedSessionId.length() > 0) {
        conversationSessionId = returnedSessionId;
        Serial.printf("Conversation session active (%u chars).\n",
                      static_cast<unsigned>(conversationSessionId.length()));
    } else {
        Serial.println("WARNING: Gateway did not return a session ID; context may not persist.");
    }
    Serial.println("Assistant response received. Reading WAV...");
    WiFiClient* stream = http.getStreamPtr();
    uint8_t wavHeader[WAV_HEADER_SIZE];
    const size_t headerRead = stream->readBytes(
        reinterpret_cast<char*>(wavHeader), WAV_HEADER_SIZE);
    if (headerRead != WAV_HEADER_SIZE ||
        memcmp(wavHeader, "RIFF", 4) != 0 ||
        memcmp(wavHeader + 8, "WAVE", 4) != 0 ||
        memcmp(wavHeader + 36, "data", 4) != 0) {
        Serial.println("ERROR: Unsupported or invalid WAV response header.");
        setLeds(false, false);
        http.end();
        return false;
    }

    const uint16_t format = readLe16(wavHeader + 20);
    const uint16_t channels = readLe16(wavHeader + 22);
    const uint32_t sampleRate = readLe32(wavHeader + 24);
    const uint16_t bitsPerSample = readLe16(wavHeader + 34);
    const uint32_t dataBytes = readLe32(wavHeader + 40);

    if (format != 1 || (channels != 1 && channels != 2) ||
        bitsPerSample != 16 || sampleRate < 8000 || sampleRate > 48000 ||
        dataBytes == 0 || dataBytes > MAX_RESPONSE_AUDIO_BYTES) {
        Serial.printf("ERROR: Unsupported WAV format: %u Hz, %u ch, %u bit, %u bytes.\n",
                      static_cast<unsigned>(sampleRate), channels, bitsPerSample,
                      static_cast<unsigned>(dataBytes));
        setLeds(false, false);
        http.end();
        return false;
    }

    uint8_t* audioData = static_cast<uint8_t*>(
        heap_caps_malloc(dataBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!audioData) {
        Serial.printf("ERROR: Not enough PSRAM for %u response bytes.\n",
                      static_cast<unsigned>(dataBytes));
        setLeds(false, false);
        http.end();
        return false;
    }

    size_t received = 0;
    while (received < dataBytes) {
        const size_t chunk = stream->readBytes(
            reinterpret_cast<char*>(audioData + received),
            min(static_cast<size_t>(1024), static_cast<size_t>(dataBytes) - received));
        if (chunk == 0) break;
        received += chunk;
    }
    http.end();

    if (received != dataBytes) {
        Serial.printf("ERROR: Incomplete audio response (%u/%u bytes).\n",
                      static_cast<unsigned>(received), static_cast<unsigned>(dataBytes));
        heap_caps_free(audioData);
        setLeds(false, false);
        return false;
    }

    const size_t inputFrames = dataBytes / (channels * 2);
    // Use 64-bit arithmetic: inputFrames * SAMPLE_RATE_HZ can exceed
    // 32-bit size_t on the ESP32 for longer assistant replies.
    const size_t outputFrames = static_cast<size_t>(
        (static_cast<uint64_t>(inputFrames) * SAMPLE_RATE_HZ + sampleRate - 1) /
        sampleRate);
    Serial.printf("Reply audio: %u Hz, %u channel(s), %.2f seconds.\n",
                  static_cast<unsigned>(sampleRate), channels,
                  static_cast<double>(inputFrames) / sampleRate);
    setLeds(false, true); // LED5: assistant is speaking
    Serial.println("Playing assistant reply...");

    size_t outPosition = 0;
    while (outPosition < outputFrames) {
        const size_t frames = min(I2S_FRAMES_PER_BUFFER, outputFrames - outPosition);
        for (size_t i = 0; i < frames; ++i) {
            const double sourcePos =
                static_cast<double>(outPosition + i) * sampleRate / SAMPLE_RATE_HZ;
            size_t index0 = static_cast<size_t>(sourcePos);
            if (index0 >= inputFrames) index0 = inputFrames - 1;
            const size_t index1 = min(index0 + 1, inputFrames - 1);
            const double fraction = sourcePos - index0;

            auto monoAt = [&](size_t index) -> int16_t {
                const size_t offset = index * channels * 2;
                const int16_t left = static_cast<int16_t>(readLe16(audioData + offset));
                if (channels == 1) return left;
                const int16_t right = static_cast<int16_t>(readLe16(audioData + offset + 2));
                return static_cast<int16_t>((static_cast<int32_t>(left) + right) / 2);
            };

            const double a = monoAt(index0);
            const double b = monoAt(index1);
            const int16_t sample = static_cast<int16_t>(a + (b - a) * fraction);
            outputBuffer[i * 2] = sample;
            outputBuffer[i * 2 + 1] = sample;
        }

        const size_t bytes = frames * 2 * sizeof(int16_t);
        const size_t written = audioKit.write(outputBuffer, bytes);
        if (written != bytes) {
            Serial.printf("WARNING: I2S wrote %u of %u bytes.\n",
                          static_cast<unsigned>(written), static_cast<unsigned>(bytes));
            break;
        }
        outPosition += frames;
    }

    heap_caps_free(audioData);
    setLeds(false, false);
    Serial.println("Assistant reply playback finished.");
    return true;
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

    Serial.printf("Audio ready: %lu Hz, volume %u%%\n",
                  static_cast<unsigned long>(SAMPLE_RATE_HZ), currentVolume);
    Serial.printf("REC=GPIO%u, PLAY=GPIO%u, VOL-=GPIO%u, VOL+=GPIO%u\n",
                  KEY_REC, KEY_PLAY, KEY_VOLUME_DOWN, KEY_VOLUME_UP);
    Serial.println("Hold KEY1/REC to record (max. 30 seconds). Press KEY4/PLAY to listen.");
    Serial.println("KEY5 lowers and KEY6 raises the volume.");
    Serial.println("LED4: recording / LED4+LED5: assistant thinking / LED5: speaking.");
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

    setLeds(true, false); // LED4: recording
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
    setLeds(false, false);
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
    pinMode(LED_STATUS, OUTPUT);
    pinMode(LED_ACTIVITY, OUTPUT);
    setLeds(false, false);
    delay(500);

    Serial.println();
    Serial.println("========================================");
    Serial.println("AI Voice Assistant - ESP32 Parrot Test");
    Serial.printf("Board: %s\n", board_config::BOARD_NAME);
    Serial.printf("Codec: %s\n", board_config::CODEC_NAME);
    Serial.println("========================================");

    setLeds(true, true); // Both LEDs while connecting to Wi-Fi
    const bool wifiConnected = initializeWiFi();
    setLeds(false, false);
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
            if (hasRecording) {
                uploadRecordingAndPlayReply();
            }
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
