#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp32-hal-psram.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <mbedtls/base64.h>
#include <cstring>
#include <ArduinoJson.h>

#include "secrets.h"

#include "AudioKitHAL.h"
#include "board_config.h"

namespace {
constexpr uint32_t SAMPLE_RATE_HZ = 16000;
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 20000;
constexpr uint32_t API_TIMEOUT_MS = 180000;
constexpr uint32_t JOB_POLL_INTERVAL_MS = 900;
constexpr uint32_t JOB_MAX_WAIT_MS = 240000;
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

bool playWavBuffer(const uint8_t* audioData, size_t totalBytes) {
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
    return true;
}

bool getAudioAndPlay(const String& path) {
    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;
    if (!http.begin(client, String(ASSISTANT_BASE_URL) + path)) return false;
    http.setTimeout(API_TIMEOUT_MS);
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
    uint8_t* data = static_cast<uint8_t*>(
        heap_caps_malloc(static_cast<size_t>(length), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!data) {
        Serial.println("Not enough PSRAM for audio.");
        http.end();
        return false;
    }
    WiFiClient* stream = http.getStreamPtr();
    size_t received = 0;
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
    const bool ok = received == static_cast<size_t>(length) &&
                    playWavBuffer(data, received);
    heap_caps_free(data);
    return ok;
}

String jsonString(const String& json, const char* key) {
    JsonDocument doc;
    if (deserializeJson(doc, json)) return String();
    return String(doc[key] | "");
}

bool uploadRecordingAndPlayReply() {
    if (!hasRecording || recordedSamples == 0) return false;

    Serial.println("\nPreparing asynchronous WAV upload...");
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
        Serial.println("ERROR: Upload allocation failed.");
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
    client.setInsecure();
    HTTPClient http;
    if (!http.begin(client, String(ASSISTANT_BASE_URL) + "/voice/jobs")) {
        heap_caps_free(body);
        return false;
    }
    http.setTimeout(API_TIMEOUT_MS);
    http.addHeader("Authorization", makeAuthorizationHeader());
    http.addHeader("Content-Type", String("multipart/form-data; boundary=") + boundary);
    setLeds(true, true);
    Serial.printf("Uploading %.2f seconds...\n",
                  static_cast<double>(recordedSamples) / SAMPLE_RATE_HZ);
    const int status = http.POST(body, bodyBytes);
    heap_caps_free(body);
    if (status != HTTP_CODE_OK && status != HTTP_CODE_ACCEPTED) {
        Serial.printf("Voice job start failed: HTTP %d\n", status);
        if (status > 0) Serial.println(http.getString());
        http.end();
        setLeds(false, false);
        return false;
    }
    const String response = http.getString();
    http.end();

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
    Serial.printf("Voice job started: %s\n", jobId.c_str());

    uint32_t lastSequence = 0;
    bool firstWaitPlayed = false;
    const uint32_t jobStarted = millis();
    String jobStatus = "processing";
    while (jobStatus == "processing" &&
           static_cast<uint32_t>(millis() - jobStarted) < JOB_MAX_WAIT_MS) {
        WiFiClientSecure pollClient;
        pollClient.setInsecure();
        HTTPClient poll;
        const String pollUrl = String(ASSISTANT_BASE_URL) +
            "/voice/jobs/" + jobId + "?after=" + String(lastSequence);
        if (!poll.begin(pollClient, pollUrl)) {
            delay(JOB_POLL_INTERVAL_MS);
            continue;
        }
        poll.setTimeout(15000);
        poll.addHeader("Authorization", makeAuthorizationHeader());
        const int pollStatus = poll.GET();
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
                        Serial.printf("Playing wait cue: %s\n", name.c_str());
                        getAudioAndPlay(String("/voice/wait-sounds/") + name);
                        firstWaitPlayed = true;
                    }
                }
            }
        } else {
            Serial.printf("Job poll HTTP %d\n", pollStatus);
        }
        poll.end();
        if (jobStatus == "processing") delay(JOB_POLL_INTERVAL_MS);
    }

    if (jobStatus != "completed") {
        Serial.printf("Voice job ended with status: %s\n", jobStatus.c_str());
        setLeds(false, false);
        return false;
    }

    WiFiClientSecure resultClient;
    resultClient.setInsecure();
    HTTPClient resultHttp;
    const String resultUrl = String(ASSISTANT_BASE_URL) +
        "/voice/jobs/" + jobId + "/result/stream";
    if (!resultHttp.begin(resultClient, resultUrl)) return false;
    resultHttp.setTimeout(API_TIMEOUT_MS);
    resultHttp.addHeader("Authorization", makeAuthorizationHeader());
    const int resultStatus = resultHttp.GET();
    if (resultStatus != HTTP_CODE_OK) {
        Serial.printf("Voice result HTTP %d\n", resultStatus);
        if (resultStatus > 0) Serial.println(resultHttp.getString());
        resultHttp.end();
        setLeds(false, false);
        return false;
    }

    const int resultLength = resultHttp.getSize();
    if (resultLength <= static_cast<int>(WAV_HEADER_SIZE) ||
        resultLength > static_cast<int>(MAX_RESPONSE_AUDIO_BYTES)) {
        Serial.printf("Unsupported result size: %d\n", resultLength);
        resultHttp.end();
        setLeds(false, false);
        return false;
    }
    uint8_t* resultData = static_cast<uint8_t*>(
        heap_caps_malloc(static_cast<size_t>(resultLength), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!resultData) {
        resultHttp.end();
        setLeds(false, false);
        return false;
    }
    WiFiClient* resultStream = resultHttp.getStreamPtr();
    size_t resultReceived = 0;
    const uint32_t resultStarted = millis();
    while (resultReceived < static_cast<size_t>(resultLength) &&
           static_cast<uint32_t>(millis() - resultStarted) < API_TIMEOUT_MS) {
        const size_t count = resultStream->readBytes(
            reinterpret_cast<char*>(resultData + resultReceived),
            min(static_cast<size_t>(1024), static_cast<size_t>(resultLength) - resultReceived));
        if (count == 0) break;
        resultReceived += count;
    }
    resultHttp.end();
    const bool played = resultReceived == static_cast<size_t>(resultLength) &&
                        playWavBuffer(resultData, resultReceived);
    heap_caps_free(resultData);
    setLeds(false, false);
    Serial.println(played ? "Assistant reply playback finished." :
                            "Assistant reply playback failed.");
    return played;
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
