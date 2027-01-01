# ESP32 Opus loopback validation

Date: 2027-01-01

## Hardware

- Board: Ai-Thinker ESP32-Audio-Kit V2.2
- Codec: ES8388 (variant 5)
- Microphone and speaker connected to the board's audio interfaces

## Test procedure

1. Hold KEY1/REC to record a short microphone sample.
2. Press KEY2 to run the Opus encode/decode loopback.
3. Compare the result with the uncompressed playback using KEY4/PLAY.

## Result

**PASS — verified on hardware.**

- The Opus codec self-test completes successfully.
- The recorded microphone audio can be encoded and decoded on the ESP32.
- The decoded recording plays through the ES8388 output.
- Playback through KEY2 sounds equivalent to the original PCM playback through KEY4.
- The loopback worker runs in a dedicated FreeRTOS task; the previous task-watchdog reset no longer occurs.

This validates the local Opus codec path only. Network streaming and end-to-end voice streaming are not yet covered by this test.
