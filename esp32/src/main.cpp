#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp32-hal-psram.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <mbedtls/base64.h>
#include <cstring>
#include <ArduinoJson.h>
#include <opus.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include "secrets.h"

#include "AudioKitHAL.h"
#include "board_config.h"

namespace {
constexpr uint32_t SAMPLE_RATE_HZ = 16000;
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 20000;
constexpr uint32_t API_TIMEOUT_MS = 180000;
constexpr uint16_t HTTP_CLIENT_TIMEOUT_MS = 60000;
constexpr uint32_t JOB_POLL_INTERVAL_MS = 900;
constexpr uint32_t JOB_MAX_WAIT_MS = 240000;
constexpr size_t WAV_HEADER_SIZE = 44;
constexpr size_t MAX_RESPONSE_AUDIO_BYTES = 2 * 1024 * 1024;
constexpr UBaseType_t AUDIO_QUEUE_LENGTH = 4;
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

struct AudioQueueItem {
    uint8_t* data;
    size_t length;
    bool isFinalReply;
};

QueueHandle_t audioQueue = nullptr;
volatile bool finalPlaybackDone = false;
volatile bool audioPlaybackActive = false;
volatile bool waitAudioTaskRunning = false;
String waitAudioTaskPath;
int16_t* recording = nullptr; // Allocated in external PSRAM
int16_t inputBuffer[I2S_BUFFER_SAMPLES];
int16_t outputBuffer[I2S_BUFFER_SAMPLES];
size_t recordedSamples = 0;
bool hasRecording = false;
uint8_t currentVolume = INITIAL_VOLUME_PERCENT;
String conversationSessionId;

struct OpusEncodeTaskContext {
    uint8_t* body = nullptr;
    size_t bodyBytes = 0;
    bool ok = false;
    volatile bool done = false;
};

OpusEncodeTaskContext opusEncodeTaskContext;

void setLeds(bool statusOn, bool activityOn) {
    digitalWrite(LED_STATUS, statusOn ? LOW : HIGH);
    digitalWrite(LED_ACTIVITY, activityOn ? LOW : HIGH);
}

void logTick(const char* label, uint32_t startedAt) {
    Serial.printf("[T+%lu ms] %-30s duration=%lu ms\n",
                  static_cast<unsigned long>(millis()),
                  label,
                  static_cast<unsigned long>(millis() - startedAt));
}

void logEvent(const char* label) {
    Serial.printf("[T+%lu ms] %s\n",
                  static_cast<unsigned long>(millis()), label);
}

volatile bool opusSelfTestDone = false;
volatile bool opusSelfTestOk = false;

void opusCodecSelfTestTask(void* parameter) {
    const uint32_t started = millis();
    int encoderError = OPUS_OK;
    int decoderError = OPUS_OK;
    OpusEncoder* encoder = opus_encoder_create(
        SAMPLE_RATE_HZ, 1, OPUS_APPLICATION_VOIP, &encoderError);
    OpusDecoder* decoder = opus_decoder_create(
        SAMPLE_RATE_HZ, 1, &decoderError);

    bool ok = encoder && decoder &&
              encoderError == OPUS_OK && decoderError == OPUS_OK;
    int16_t pcm[320];
    int16_t decoded[1920];
    uint8_t packet[1276];
    int encodedBytes = OPUS_INTERNAL_ERROR;
    int decodedSamples = OPUS_INTERNAL_ERROR;

    if (ok) {
        for (size_t i = 0; i < 320; ++i) {
            pcm[i] = (i % 40 < 20) ? 5000 : -5000;
        }
        encodedBytes = opus_encode(encoder, pcm, 320, packet, sizeof(packet));
        ok = encodedBytes > 0;
    }
    if (ok) {
        decodedSamples = opus_decode(
            decoder, packet, encodedBytes, decoded, 1920, 0);
        ok = decodedSamples == 320;
    }

    if (encoder) opus_encoder_destroy(encoder);
    if (decoder) opus_decoder_destroy(decoder);

    opusSelfTestOk = ok;
    opusSelfTestDone = true;
    Serial.printf(
        "[T+%lu ms] OPUS_SELF_TEST %s encoded=%d decoded_samples=%d duration=%lu ms\n",
        static_cast<unsigned long>(millis()),
        ok ? "PASS" : "FAIL",
        encodedBytes,
        decodedSamples,
        static_cast<unsigned long>(millis() - started));
    vTaskDelete(nullptr);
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

    http.setTimeout(HTTP_CLIENT_TIMEOUT_MS);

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

bool playWavBuffer(const uint8_t* audioData, size_t totalBytes) {
    const uint32_t playbackStartedAt = millis();
    Serial.printf("[T+%lu ms] PLAYBACK_START bytes=%u\n",
                  static_cast<unsigned long>(playbackStartedAt),
                  static_cast<unsigned>(totalBytes));
    if (totalBytes <= WAV_HEADER_SIZE ||
        memcmp(audioData, "RIFF", 4) != 0 ||
        memcmp(audioData + 8, "WAVE", 4) != 0 ||
        memcmp(audioData + 36, "data", 4) != 0) {
        Serial.println("ERROR: Invalid WAV response.");
        return false;
    }

    const uint16_t format = readLe16(audioData + 20);
    const uint16_t channels = readLe16(audioData + 22);
    const uint32_t sampleRate = readLe32(audioData + 24);
    const uint16_t bitsPerSample = readLe16(audioData + 34);
    const uint32_t dataBytes = readLe32(audioData + 40);
    if (format != 1 || (channels != 1 && channels != 2) ||
        bitsPerSample != 16 || sampleRate < 8000 || sampleRate > 48000 ||
        dataBytes == 0 || dataBytes > totalBytes - WAV_HEADER_SIZE) {
        Serial.println("ERROR: Unsupported WAV format.");
        return false;
    }

    const uint8_t* pcm = audioData + WAV_HEADER_SIZE;
    const size_t inputFrames = dataBytes / (channels * 2);
    const size_t outputFrames = static_cast<size_t>(
        (static_cast<uint64_t>(inputFrames) * SAMPLE_RATE_HZ + sampleRate - 1) / sampleRate);
    setLeds(false, true);
    for (size_t out = 0; out < outputFrames;) {
        const size_t frames = min(I2S_FRAMES_PER_BUFFER, outputFrames - out);
        for (size_t i = 0; i < frames; ++i) {
            size_t index = static_cast<size_t>(
                static_cast<uint64_t>(out + i) * sampleRate / SAMPLE_RATE_HZ);
            if (index >= inputFrames) index = inputFrames - 1;
            const size_t offset = index * channels * 2;
            const int16_t left = static_cast<int16_t>(readLe16(pcm + offset));
            int16_t sample = left;
            if (channels == 2) {
                const int16_t right = static_cast<int16_t>(readLe16(pcm + offset + 2));
                sample = static_cast<int16_t>((static_cast<int32_t>(left) + right) / 2);
            }
            outputBuffer[i * 2] = sample;
            outputBuffer[i * 2 + 1] = sample;
        }
        const size_t bytes = frames * 2 * sizeof(int16_t);
        if (audioKit.write(outputBuffer, bytes) != bytes) {
            Serial.println("WARNING: Short I2S write.");
            return false;
        }
        out += frames;
    }
    setLeds(false, false);
    logTick("PLAYBACK_FINISHED", playbackStartedAt);
    return true;
}

bool downloadAndPlayOpusStream(const String& path) {
    const uint32_t startedAt = millis();
    Serial.printf("[T+%lu ms] OPUS_DOWNLINK_START %s\n",
                  static_cast<unsigned long>(startedAt), path.c_str());

    // Wait until any queued wait cue has finished using the I2S device.
    while (audioPlaybackActive || uxQueueMessagesWaiting(audioQueue) > 0) delay(10);

    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;
    if (!http.begin(client, String(ASSISTANT_BASE_URL) + path)) return false;
    http.setTimeout(HTTP_CLIENT_TIMEOUT_MS);
    http.addHeader("Authorization", makeAuthorizationHeader());

    const int status = http.GET();
    if (status != HTTP_CODE_OK) {
        Serial.printf("Opus response GET failed: HTTP %d\n", status);
        if (status > 0) Serial.println(http.getString());
        http.end();
        return false;
    }

    const int length = http.getSize();
    if (length <= 0 || length > static_cast<int>(MAX_RESPONSE_AUDIO_BYTES)) {
        Serial.printf("Unsupported Opus response size: %d\n", length);
        http.end();
        return false;
    }

    WiFiClient* stream = http.getStreamPtr();
    int decoderError = OPUS_OK;
    OpusDecoder* decoder = opus_decoder_create(SAMPLE_RATE_HZ, 1, &decoderError);
    if (!decoder || decoderError != OPUS_OK) {
        Serial.printf("Opus downlink decoder init failed: %d\n", decoderError);
        if (decoder) opus_decoder_destroy(decoder);
        http.end();
        return false;
    }

    setLeds(false, true);
    int16_t decoded[1920];
    uint8_t packet[1275];
    size_t received = 0;
    size_t framesPlayed = 0;
    bool ok = true;

    while (received < static_cast<size_t>(length)) {
        uint8_t header[2];
        const size_t headerBytes = stream->readBytes(
            reinterpret_cast<char*>(header), sizeof(header));
        if (headerBytes != sizeof(header)) {
            Serial.println("Opus downlink: incomplete packet header.");
            ok = false;
            break;
        }
        received += sizeof(header);
        const size_t packetBytes =
            (static_cast<size_t>(header[0]) << 8) | header[1];
        if (packetBytes == 0 || packetBytes > sizeof(packet) ||
            received + packetBytes > static_cast<size_t>(length)) {
            Serial.printf("Opus downlink: invalid packet length %u.\n",
                          static_cast<unsigned>(packetBytes));
            ok = false;
            break;
        }

        const size_t payloadBytes = stream->readBytes(
            reinterpret_cast<char*>(packet), packetBytes);
        if (payloadBytes != packetBytes) {
            Serial.println("Opus downlink: incomplete packet payload.");
            ok = false;
            break;
        }
        received += payloadBytes;

        const int samples = opus_decode(
            decoder, packet, static_cast<opus_int32>(packetBytes),
            decoded, 1920, 0);
        if (samples != 320) {
            Serial.printf("Opus downlink: decode failed (%d samples).\n", samples);
            ok = false;
            break;
        }

        size_t outputPosition = 0;
        while (outputPosition < 320) {
            const size_t frames = min(I2S_FRAMES_PER_BUFFER,
                                      static_cast<size_t>(320) - outputPosition);
            for (size_t i = 0; i < frames; ++i) {
                const int16_t sample = decoded[outputPosition + i];
                outputBuffer[i * 2] = sample;
                outputBuffer[i * 2 + 1] = sample;
            }
            const size_t outputBytes = frames * 2 * sizeof(int16_t);
            if (audioKit.write(outputBuffer, outputBytes) != outputBytes) {
                Serial.println("Opus downlink: I2S write failed.");
                ok = false;
                break;
            }
            outputPosition += frames;
        }
        if (!ok) break;
        ++framesPlayed;
        if ((framesPlayed % 50) == 0) vTaskDelay(pdMS_TO_TICKS(1));
    }

    opus_decoder_destroy(decoder);
    http.end();
    setLeds(false, false);
    Serial.printf("[T+%lu ms] OPUS_DOWNLINK_%s frames=%u bytes=%u ",
                  static_cast<unsigned long>(millis()),
                  ok ? "DONE" : "FAILED",
                  static_cast<unsigned>(framesPlayed),
                  static_cast<unsigned>(received));
    logTick("OPUS_DOWNLINK_DURATION", startedAt);
    return ok && received == static_cast<size_t>(length);
}

struct WaitAudioTaskContext {
    volatile bool done = false;
    bool ok = false;
};

WaitAudioTaskContext waitAudioTaskContext;

void waitAudioStreamWorkerTask(void* parameter) {
    auto* context = static_cast<WaitAudioTaskContext*>(parameter);
    // downloadAndPlayOpusStream owns and closes its HTTPS/Opus resources before returning.
    const bool ok = downloadAndPlayOpusStream(waitAudioTaskPath);
    context->ok = ok;
    context->done = true;
    waitAudioTaskRunning = false;
    vTaskDelete(nullptr);
}

bool startWaitAudioStream(const String& name) {
    if (waitAudioTaskRunning) {
        Serial.printf("WAIT_AUDIO_SKIPPED busy name=%s\\n", name.c_str());
        return false;
    }
    waitAudioTaskPath = String("/voice/wait-sounds/") + name + "/opus-stream";
    waitAudioTaskContext.done = false;
    waitAudioTaskContext.ok = false;
    waitAudioTaskRunning = true;
    const BaseType_t result = xTaskCreatePinnedToCore(
        waitAudioStreamWorkerTask, "waitAudio", 16384,
        &waitAudioTaskContext, 2, nullptr, 0);
    if (result != pdPASS) {
        waitAudioTaskRunning = false;
        Serial.println("ERROR: Could not start wait-audio streaming task.");
        return false;
    }
    Serial.printf("WAIT_AUDIO_STREAM_STARTED name=%s\\n", name.c_str());
    return true;
}

bool downloadAudioBuffer(const String& path, uint8_t*& data, size_t& received) {
    const uint32_t downloadStartedAt = millis();
    Serial.printf("[T+%lu ms] DOWNLOAD_START %s\n",
                  static_cast<unsigned long>(downloadStartedAt), path.c_str());
    data = nullptr;
    received = 0;

    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;
    if (!http.begin(client, String(ASSISTANT_BASE_URL) + path)) return false;
    http.setTimeout(HTTP_CLIENT_TIMEOUT_MS);
    http.addHeader("Authorization", makeAuthorizationHeader());
    const int status = http.GET();
    if (status != HTTP_CODE_OK) {
        Serial.printf("Audio GET failed: HTTP %d\n", status);
        http.end();
        return false;
    }

    const int length = http.getSize();
    if (length <= static_cast<int>(WAV_HEADER_SIZE) ||
        length > static_cast<int>(MAX_RESPONSE_AUDIO_BYTES)) {
        Serial.printf("Unsupported audio size: %d\n", length);
        http.end();
        return false;
    }

    data = static_cast<uint8_t*>(
        heap_caps_malloc(static_cast<size_t>(length), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!data) {
        Serial.println("Not enough PSRAM for audio.");
        http.end();
        return false;
    }

    WiFiClient* stream = http.getStreamPtr();
    const uint32_t started = millis();
    while (received < static_cast<size_t>(length) &&
           static_cast<uint32_t>(millis() - started) < API_TIMEOUT_MS) {
        const size_t count = stream->readBytes(
            reinterpret_cast<char*>(data + received),
            min(static_cast<size_t>(1024), static_cast<size_t>(length) - received));
        if (count == 0) break;
        received += count;
    }
    http.end();

    if (received != static_cast<size_t>(length)) {
        Serial.printf("[T+%lu ms] DOWNLOAD_INCOMPLETE %u/%d bytes\n",
                      static_cast<unsigned long>(millis()),
                      static_cast<unsigned>(received), length);
        heap_caps_free(data);
        data = nullptr;
        received = 0;
        return false;
    }
    Serial.printf("[T+%lu ms] DOWNLOAD_DONE bytes=%u ",
                  static_cast<unsigned long>(millis()),
                  static_cast<unsigned>(received));
    logTick("DOWNLOAD_DURATION", downloadStartedAt);
    return true;
}

bool queueAudio(uint8_t* data, size_t length, bool isFinalReply) {
    if (!audioQueue || !data || length == 0) return false;
    AudioQueueItem item{data, length, isFinalReply};
    const TickType_t wait = isFinalReply ? pdMS_TO_TICKS(30000) : 0;
    if (xQueueSend(audioQueue, &item, wait) != pdTRUE) {
        Serial.println("Audio queue full; dropping wait cue.");
        return false;
    }
    return true;
}

void audioPlaybackTask(void* parameter) {
    AudioQueueItem item{};
    for (;;) {
        if (xQueueReceive(audioQueue, &item, portMAX_DELAY) == pdTRUE) {
            Serial.printf("[T+%lu ms] AUDIO_QUEUE_DEQUEUE bytes=%u%s\n",
                          static_cast<unsigned long>(millis()),
                          static_cast<unsigned>(item.length),
                          item.isFinalReply ? " FINAL" : " WAIT");
            audioPlaybackActive = true;
            const bool ok = playWavBuffer(item.data, item.length);
            audioPlaybackActive = false;
            heap_caps_free(item.data);
            if (item.isFinalReply) {
                Serial.println(ok ? "Audio task: final reply finished." :
                                    "Audio task: final reply playback failed.");
                finalPlaybackDone = true;
            }
        }
    }
}

String jsonString(const String& json, const char* key) {
    JsonDocument doc;
    if (deserializeJson(doc, json)) return String();
    return String(doc[key] | "");
}

bool playRecordingOpusTest() {
    if (!hasRecording || recordedSamples == 0) {
        Serial.println("No recording available. Hold KEY1/REC first.");
        return false;
    }

    const uint32_t startedAt = millis();
    int encoderError = OPUS_OK;
    int decoderError = OPUS_OK;
    OpusEncoder* encoder = opus_encoder_create(
        SAMPLE_RATE_HZ, 1, OPUS_APPLICATION_VOIP, &encoderError);
    OpusDecoder* decoder = opus_decoder_create(
        SAMPLE_RATE_HZ, 1, &decoderError);

    if (!encoder || !decoder ||
        encoderError != OPUS_OK || decoderError != OPUS_OK) {
        Serial.printf("OPUS_LOOPBACK_INIT_FAIL encoder=%d decoder=%d\n",
                      encoderError, decoderError);
        if (encoder) opus_encoder_destroy(encoder);
        if (decoder) opus_decoder_destroy(decoder);
        return false;
    }

    opus_encoder_ctl(encoder, OPUS_SET_BITRATE(24000));
    opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(5));
    opus_encoder_ctl(encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));

    constexpr size_t OPUS_FRAME_SAMPLES = 320; // 20 ms at 16 kHz
    int16_t inputFrame[OPUS_FRAME_SAMPLES];
    int16_t decodedFrame[OPUS_FRAME_SAMPLES];
    uint8_t packet[1276];
    size_t encodedTotal = 0;
    size_t framesEncoded = 0;
    size_t position = 0;
    bool ok = true;

    Serial.printf("[T+%lu ms] OPUS_LOOPBACK_START samples=%u frame_ms=20 bitrate=24000\n",
                  static_cast<unsigned long>(millis()),
                  static_cast<unsigned>(recordedSamples));
    setLeds(false, true);

    while (position < recordedSamples) {
        const size_t remaining = recordedSamples - position;
        const size_t validSamples = min(OPUS_FRAME_SAMPLES, remaining);
        memcpy(inputFrame, recording + position, validSamples * sizeof(int16_t));
        if (validSamples < OPUS_FRAME_SAMPLES) {
            memset(inputFrame + validSamples, 0,
                   (OPUS_FRAME_SAMPLES - validSamples) * sizeof(int16_t));
        }

        const int packetBytes = opus_encode(
            encoder, inputFrame, OPUS_FRAME_SAMPLES, packet, sizeof(packet));
        if (packetBytes <= 0) {
            Serial.printf("OPUS_LOOPBACK_ENCODE_FAIL code=%d frame=%u\n",
                          packetBytes, static_cast<unsigned>(framesEncoded));
            ok = false;
            break;
        }

        const int decodedSamples = opus_decode(
            decoder, packet, packetBytes, decodedFrame,
            OPUS_FRAME_SAMPLES, 0);
        if (decodedSamples != static_cast<int>(OPUS_FRAME_SAMPLES)) {
            Serial.printf("OPUS_LOOPBACK_DECODE_FAIL code=%d frame=%u\n",
                          decodedSamples, static_cast<unsigned>(framesEncoded));
            ok = false;
            break;
        }

        encodedTotal += static_cast<size_t>(packetBytes);
        ++framesEncoded;

        // Feed decoded PCM directly to I2S. No WAV container or file is used.
        size_t outputPosition = 0;
        const size_t samplesToPlay = min(validSamples,
                                         static_cast<size_t>(decodedSamples));
        while (outputPosition < samplesToPlay) {
            const size_t frames = min(I2S_FRAMES_PER_BUFFER,
                                      samplesToPlay - outputPosition);
            for (size_t i = 0; i < frames; ++i) {
                const int16_t sample = decodedFrame[outputPosition + i];
                outputBuffer[i * 2] = sample;
                outputBuffer[i * 2 + 1] = sample;
            }
            const size_t bytes = frames * 2 * sizeof(int16_t);
            if (audioKit.write(outputBuffer, bytes) != bytes) {
                Serial.println("OPUS_LOOPBACK_I2S_WRITE_FAIL");
                ok = false;
                break;
            }
            outputPosition += frames;
        }
        if (!ok) break;
        position += validSamples;

        // Opus processing runs in the Arduino loop task. Yield regularly so
        // the ESP32 scheduler and watchdog can service the other system tasks.
        if ((framesEncoded % 4) == 0) {
            Serial.printf("OPUS_LOOPBACK_PROGRESS frames=%u/%u\\n",
                          static_cast<unsigned>(framesEncoded),
                          static_cast<unsigned>((recordedSamples + OPUS_FRAME_SAMPLES - 1) /
                                                OPUS_FRAME_SAMPLES));
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    setLeds(false, false);
    opus_encoder_destroy(encoder);
    opus_decoder_destroy(decoder);

    const uint32_t elapsed = millis() - startedAt;
    const size_t rawBytes = recordedSamples * sizeof(int16_t);
    Serial.printf(
        "[T+%lu ms] OPUS_LOOPBACK_%s frames=%u raw_bytes=%u opus_bytes=%u "
        "ratio=%.2f%% duration=%lu ms\n",
        static_cast<unsigned long>(millis()),
        ok ? "PASS" : "FAIL",
        static_cast<unsigned>(framesEncoded),
        static_cast<unsigned>(rawBytes),
        static_cast<unsigned>(encodedTotal),
        rawBytes ? (100.0 * encodedTotal / rawBytes) : 0.0,
        static_cast<unsigned long>(elapsed));
    return ok;
}

volatile bool opusLoopbackTaskDone = false;
volatile bool opusLoopbackTaskOk = false;

void opusLoopbackWorkerTask(void* parameter) {
    opusLoopbackTaskOk = playRecordingOpusTest();
    opusLoopbackTaskDone = true;
    vTaskDelete(nullptr);
}

void runOpusLoopbackTask() {
    opusLoopbackTaskDone = false;
    opusLoopbackTaskOk = false;
    Serial.println("OPUS_LOOPBACK_TASK_START core=0 stack=32768");
    const BaseType_t result = xTaskCreatePinnedToCore(
        opusLoopbackWorkerTask, "opusLoopback", 32768, nullptr, 2, nullptr, 0);
    if (result != pdPASS) {
        Serial.println("OPUS_LOOPBACK_TASK_CREATE_FAIL");
        return;
    }
    while (!opusLoopbackTaskDone) {
        delay(10);
    }
    Serial.printf("OPUS_LOOPBACK_TASK_%s\\n",
                  opusLoopbackTaskOk ? "DONE" : "FAILED");
}

bool encodeRecordingToOpusStreamImpl(uint8_t*& body, size_t& bodyBytes) {
    body = nullptr;
    bodyBytes = 0;
    if (!hasRecording || recordedSamples == 0) return false;

    constexpr size_t FRAME_SAMPLES = 320; // 20 ms at 16 kHz
    constexpr size_t MAX_PACKET_BYTES = 1275;
    const size_t frameCount = (recordedSamples + FRAME_SAMPLES - 1) / FRAME_SAMPLES;
    const size_t capacity = frameCount * (MAX_PACKET_BYTES + 2);
    body = static_cast<uint8_t*>(heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!body) {
        Serial.println("ERROR: Could not allocate Opus upload buffer.");
        return false;
    }

    int encoderError = OPUS_OK;
    OpusEncoder* encoder = opus_encoder_create(SAMPLE_RATE_HZ, 1, OPUS_APPLICATION_VOIP, &encoderError);
    if (!encoder || encoderError != OPUS_OK) {
        Serial.printf("ERROR: Opus encoder init failed: %d\n", encoderError);
        if (encoder) opus_encoder_destroy(encoder);
        heap_caps_free(body);
        body = nullptr;
        return false;
    }
    opus_encoder_ctl(encoder, OPUS_SET_BITRATE(24000));
    opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(5));
    opus_encoder_ctl(encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));

    int16_t frame[FRAME_SAMPLES];
    uint8_t packet[MAX_PACKET_BYTES];
    size_t position = 0;
    size_t written = 0;
    bool ok = true;
    while (position < recordedSamples) {
        const size_t valid = min(FRAME_SAMPLES, recordedSamples - position);
        memcpy(frame, recording + position, valid * sizeof(int16_t));
        if (valid < FRAME_SAMPLES) memset(frame + valid, 0, (FRAME_SAMPLES - valid) * sizeof(int16_t));
        const int packetBytes = opus_encode(encoder, frame, FRAME_SAMPLES, packet, sizeof(packet));
        if (packetBytes <= 0 || packetBytes > static_cast<int>(MAX_PACKET_BYTES)) {
            Serial.printf("ERROR: Opus encode failed at frame %u: %d\n", static_cast<unsigned>(position / FRAME_SAMPLES), packetBytes);
            ok = false;
            break;
        }
        body[written++] = static_cast<uint8_t>(packetBytes >> 8);
        body[written++] = static_cast<uint8_t>(packetBytes);
        memcpy(body + written, packet, static_cast<size_t>(packetBytes));
        written += static_cast<size_t>(packetBytes);
        position += valid;
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    opus_encoder_destroy(encoder);
    if (!ok) {
        heap_caps_free(body);
        body = nullptr;
        return false;
    }
    bodyBytes = written;
    Serial.printf("OPUS_UPLOAD_ENCODED frames=%u bytes=%u\n", static_cast<unsigned>(frameCount), static_cast<unsigned>(bodyBytes));
    return true;
}
void opusEncodeWorkerTask(void* parameter) {
    auto* context = static_cast<OpusEncodeTaskContext*>(parameter);
    uint8_t* body = nullptr;
    size_t bodyBytes = 0;
    const bool ok = encodeRecordingToOpusStreamImpl(body, bodyBytes);
    context->body = body;
    context->bodyBytes = bodyBytes;
    context->ok = ok;
    context->done = true;
    vTaskDelete(nullptr);
}

bool encodeRecordingToOpusStream(uint8_t*& body, size_t& bodyBytes) {
    body = nullptr;
    bodyBytes = 0;
    opusEncodeTaskContext.body = nullptr;
    opusEncodeTaskContext.bodyBytes = 0;
    opusEncodeTaskContext.ok = false;
    opusEncodeTaskContext.done = false;

    Serial.println("Starting Opus encoder task on core 0...");
    const BaseType_t result = xTaskCreatePinnedToCore(
        opusEncodeWorkerTask, "opusEncode", 32768,
        &opusEncodeTaskContext, 2, nullptr, 0);
    if (result != pdPASS) {
        Serial.println("ERROR: Could not start Opus encoder task.");
        return false;
    }

    while (!opusEncodeTaskContext.done) {
        delay(10);
    }

    body = opusEncodeTaskContext.body;
    bodyBytes = opusEncodeTaskContext.bodyBytes;
    Serial.printf("OPUS_ENCODER_TASK_%s\\n",
                  opusEncodeTaskContext.ok ? "DONE" : "FAILED");
    return opusEncodeTaskContext.ok;
}

struct OpusUploadTaskContext {
    uint8_t* body = nullptr;
    size_t bodyBytes = 0;
    int status = HTTPC_ERROR_CONNECTION_REFUSED;
    String response;
    volatile bool done = false;
};

OpusUploadTaskContext opusUploadTaskContext;

void opusUploadWorkerTask(void* parameter) {
    auto* context = static_cast<OpusUploadTaskContext*>(parameter);

    // Keep all C++ objects in an inner scope. Their destructors must run
    // before this FreeRTOS task deletes itself; vTaskDelete() does not unwind
    // the C++ stack and therefore does not invoke automatic-object destructors.
    {
        WiFiClientSecure client;
        client.setInsecure();
        HTTPClient http;

        String uploadUrl = String(ASSISTANT_BASE_URL) + "/voice/opus-stream";
        if (conversationSessionId.length() > 0) {
            uploadUrl += "?session_id=" + conversationSessionId;
        }

        int status = HTTPC_ERROR_CONNECTION_REFUSED;
        String response;
        if (http.begin(client, uploadUrl)) {
            http.setTimeout(HTTP_CLIENT_TIMEOUT_MS);
            http.addHeader("Authorization", makeAuthorizationHeader());
            http.addHeader("Content-Type", "application/octet-stream");
            status = http.POST(context->body, context->bodyBytes);
            if (status > 0) response = http.getString();
            http.end();
        }

        context->status = status;
        context->response = response;
    }

    context->done = true;
    vTaskDelete(nullptr);
}

bool postOpusUploadInTask(uint8_t* body, size_t bodyBytes,
                          int& status, String& response) {
    opusUploadTaskContext.body = body;
    opusUploadTaskContext.bodyBytes = bodyBytes;
    opusUploadTaskContext.status = HTTPC_ERROR_CONNECTION_REFUSED;
    opusUploadTaskContext.response = String();
    opusUploadTaskContext.done = false;

    Serial.println("Starting HTTPS upload task on core 0 (stack=32768)...");
    const BaseType_t result = xTaskCreatePinnedToCore(
        opusUploadWorkerTask, "opusUpload", 32768,
        &opusUploadTaskContext, 2, nullptr, 0);
    if (result != pdPASS) {
        Serial.println("ERROR: Could not start HTTPS upload task.");
        return false;
    }

    while (!opusUploadTaskContext.done) delay(10);
    status = opusUploadTaskContext.status;
    response = opusUploadTaskContext.response;
    Serial.printf("OPUS_UPLOAD_TASK_DONE status=%d\\n", status);
    return true;
}

bool uploadRecordingAndPlayReply() {
    if (!hasRecording || recordedSamples == 0) return false;

    const uint32_t requestStartedAt = millis();
    logEvent("REQUEST_BEGIN");
    Serial.printf("[T+%lu ms] RECORDING_AUDIO samples=%u seconds=%.2f\n",
                  static_cast<unsigned long>(millis()),
                  static_cast<unsigned>(recordedSamples),
                  static_cast<double>(recordedSamples) / SAMPLE_RATE_HZ);
    Serial.println("\nPreparing framed Opus upload...");
    uint8_t* body = nullptr;
    size_t bodyBytes = 0;
    if (!encodeRecordingToOpusStream(body, bodyBytes)) return false;

    setLeds(true, true);
    Serial.printf("Uploading %.2f seconds as Opus...\n",
                  static_cast<double>(recordedSamples) / SAMPLE_RATE_HZ);

    Serial.printf("UPLOAD_DIAG body=%p bytes=%u internal_free=%u internal_largest=%u internal_min=%u psram_free=%u loop_stack_hwm=%u\n",
                  body,
                  static_cast<unsigned>(bodyBytes),
                  static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                  static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    const bool heapIntact = heap_caps_check_integrity_all(true);
    Serial.printf("UPLOAD_DIAG_HEAP_%s\n", heapIntact ? "OK" : "CORRUPT");
    if (!heapIntact) {
        heap_caps_free(body);
        setLeds(false, false);
        return false;
    }

    const uint32_t uploadStartedAt = millis();
    Serial.printf("[T+%lu ms] OPUS_UPLOAD_START bytes=%u\n",
                  static_cast<unsigned long>(uploadStartedAt),
                  static_cast<unsigned>(bodyBytes));
    int status = HTTPC_ERROR_CONNECTION_REFUSED;
    String response;
    const bool taskStarted = postOpusUploadInTask(body, bodyBytes, status, response);
    logTick("UPLOAD_POST_COMPLETE", uploadStartedAt);
    heap_caps_free(body);
    if (!taskStarted) {
        setLeds(false, false);
        return false;
    }
    if (status != HTTP_CODE_OK && status != HTTP_CODE_ACCEPTED) {
        Serial.printf("Voice job start failed: HTTP %d\n", status);
        if (status > 0) Serial.println(response);
        setLeds(false, false);
        return false;
    }

    JsonDocument startDoc;
    if (deserializeJson(startDoc, response)) {
        Serial.println("ERROR: Invalid job response JSON.");
        setLeds(false, false);
        return false;
    }
    const String jobId = startDoc["job_id"] | "";
    const String returnedSession = startDoc["session_id"] | "";
    if (jobId.isEmpty()) {
        Serial.println("ERROR: Gateway did not return a job ID.");
        setLeds(false, false);
        return false;
    }
    if (!returnedSession.isEmpty()) conversationSessionId = returnedSession;
    Serial.printf("[T+%lu ms] JOB_ACCEPTED id=%s\n",
                  static_cast<unsigned long>(millis()), jobId.c_str());

    uint32_t lastSequence = 0;
    const uint32_t jobStarted = millis();
    String jobStatus = "processing";
    while (jobStatus == "processing" &&
           static_cast<uint32_t>(millis() - jobStarted) < JOB_MAX_WAIT_MS) {
        String waitCueNames[4];
        size_t waitCueCount = 0;

        Serial.printf("TLS_DIAG_BEFORE_POLL internal_free=%u internal_largest=%u internal_min=%u\n",
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
                      static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)));

        {
            WiFiClientSecure pollClient;
            pollClient.setInsecure();
            HTTPClient poll;
            const String pollUrl = String(ASSISTANT_BASE_URL) +
                "/voice/jobs/" + jobId + "?after=" + String(lastSequence);
            if (!poll.begin(pollClient, pollUrl)) {
                Serial.println("JOB_POLL_BEGIN_FAILED");
                delay(JOB_POLL_INTERVAL_MS);
                continue;
            }
            poll.setTimeout(15000);
            poll.addHeader("Authorization", makeAuthorizationHeader());
            const uint32_t pollStartedAt = millis();
            const int pollStatus = poll.GET();
            Serial.printf("[T+%lu ms] JOB_POLL status=%d latency=%lu ms\n",
                          static_cast<unsigned long>(millis()), pollStatus,
                          static_cast<unsigned long>(millis() - pollStartedAt));
            if (pollStatus == HTTP_CODE_OK) {
                const String statusJson = poll.getString();
                JsonDocument statusDoc;
                if (!deserializeJson(statusDoc, statusJson)) {
                    jobStatus = statusDoc["status"] | "processing";
                    JsonArray events = statusDoc["wait_sounds"].as<JsonArray>();
                    for (JsonObject event : events) {
                        const uint32_t sequence = event["sequence"] | 0;
                        const String name = event["name"] | "";
                        if (sequence > lastSequence && !name.isEmpty()) {
                            lastSequence = sequence;
                            if (waitCueCount < 4) {
                                waitCueNames[waitCueCount++] = name;
                            } else {
                                Serial.println("WARNING: More than four wait cues in one poll; extras skipped.");
                            }
                        }
                    }
                }
            } else {
                Serial.printf("Job poll HTTP %d\n", pollStatus);
            }
            poll.end();
        } // Ensure the poll TLS client is destroyed before opening another HTTPS connection.

        Serial.printf("TLS_DIAG_AFTER_POLL internal_free=%u internal_largest=%u internal_min=%u\n",
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
                      static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)));

        // Stream the cue in a dedicated task while the main task keeps polling the job.
        for (size_t i = 0; i < waitCueCount; ++i) {
            const String& name = waitCueNames[i];
            Serial.printf("[T+%lu ms] WAIT_CUE_EVENT seq=%lu name=%s\n",
                          static_cast<unsigned long>(millis()),
                          static_cast<unsigned long>(lastSequence), name.c_str());
            startWaitAudioStream(name);
        }

        if (jobStatus == "processing") delay(JOB_POLL_INTERVAL_MS);
    }

    if (jobStatus != "completed") {
        Serial.printf("Voice job ended with status: %s\n", jobStatus.c_str());
        setLeds(false, false);
        return false;
    }

    // Let the currently playing wait cue finish before the final reply takes I2S.
    while (waitAudioTaskRunning) delay(10);
    logTick("JOB_PROCESSING_TOTAL", requestStartedAt);
    logEvent("FINAL_REPLY_DOWNLOAD_BEGIN");
    // Decode and play each Opus packet as it arrives instead of buffering a WAV.
    const bool playbackOk = downloadAndPlayOpusStream(
        String("/voice/jobs/") + jobId + "/result/opus-stream");
    setLeds(false, false);
    Serial.println(playbackOk ? "Assistant reply playback finished." :
                                "Assistant reply playback failed.");
    logTick("REQUEST_TOTAL", requestStartedAt);
    return playbackOk;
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
    Serial.println("KEY2 plays the last recording through the Opus encode/decode loopback.");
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

    const uint32_t recordingStartedAt = millis();
    setLeds(true, false); // LED4: recording
    logEvent("RECORDING_START");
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
    logTick("RECORDING_FINISHED", recordingStartedAt);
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
    Serial.println("AI Voice Assistant - ESP32");
    Serial.println("Firmware: 0.4.0-opus-audio");
    Serial.println("Audio: Opus uplink + Opus downlink");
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
        Serial.println("Firmware halted. Check the serial log.");
        while (true) {
            delay(1000);
        }
    }

    opusSelfTestDone = false;
    opusSelfTestOk = false;
    const BaseType_t opusTaskResult = xTaskCreatePinnedToCore(
        opusCodecSelfTestTask, "opusSelfTest", 32768, nullptr, 1, nullptr, 0);
    if (opusTaskResult == pdPASS) {
        while (!opusSelfTestDone) delay(10);
    } else {
        Serial.println("WARNING: Could not start Opus self-test task.");
    }

    audioQueue = xQueueCreate(AUDIO_QUEUE_LENGTH, sizeof(AudioQueueItem));
    if (!audioQueue) {
        Serial.println("ERROR: Could not create audio queue.");
        while (true) delay(1000);
    }

    const BaseType_t taskResult = xTaskCreatePinnedToCore(
        audioPlaybackTask, "audioPlayback", 4096, nullptr, 2, nullptr, 1);
    if (taskResult != pdPASS) {
        Serial.println("ERROR: Could not start audio playback task.");
        while (true) delay(1000);
    }
    Serial.println("Audio playback task started on core 1.");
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

    if (digitalRead(KEY_MODE) == LOW) {
        delay(25);
        if (digitalRead(KEY_MODE) == LOW) {
            runOpusLoopbackTask();
            while (digitalRead(KEY_MODE) == LOW) {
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
