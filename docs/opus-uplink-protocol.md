# Opus uplink protocol (ESP32 to gateway)

Status: gateway receiver and an ESP32 Opus upload test path are implemented. The current firmware encodes after recording; encoding and transmission during capture are the next step.

## Transport

- Method: `POST`
- Path: `/voice/opus-stream` (under the configured reverse-proxy prefix, currently `/assistant`)
- Content-Type: `application/octet-stream`
- Authentication: the same HTTP Basic credentials used by the existing voice endpoints
- Request body: HTTP streaming body; a known Content-Length is not required.

## Binary framing

The request body is a sequence of records. HTTP transfer chunks and Opus records are independent; a record may be split across any number of HTTP chunks.

Each record is:

1. Two-byte unsigned packet length, big-endian.
2. Exactly that many bytes containing one Opus packet.

Audio format:

- Opus, mono, 16,000 Hz
- 20 ms per packet (320 decoded samples)
- Target bitrate: 24 kbit/s
- Maximum packet size accepted by the gateway: 1,275 bytes
- Maximum recording duration: 30 seconds

## Gateway behaviour

The gateway decodes packets incrementally as request bytes arrive, creates a temporary in-memory WAV representation after the final packet, and hands it to the existing asynchronous voice-job pipeline. The current ESP32 test path first encodes the completed recording into a PSRAM buffer and then POSTs that buffer. It validates framing, transport, decoding, and the existing job pipeline, but does not yet overlap capture with network transmission. Existing WAV endpoints and job polling remain unchanged.

Malformed, incomplete, empty, overlong, or unsupported-duration streams are rejected with HTTP 400 or 413.

## Reverse proxy

For genuine live forwarding through nginx, the `/assistant/voice/opus-stream` location must disable request buffering (`proxy_request_buffering off`). Otherwise nginx may buffer the complete request before forwarding it to FastAPI. The ESP32 client implementation and nginx adjustment are intentionally separate follow-up steps.

## Compatibility

This is a new endpoint. The current `/voice`, `/voice/jobs`, and WAV result endpoints remain available and unchanged.

## Opus downlink (gateway to ESP32)

The gateway exposes `GET /voice/jobs/{job_id}/result/opus-stream`. It converts the completed Piper WAV response to mono 16 kHz Opus, using 20 ms packets and the same two-byte big-endian length prefix as the uplink. The response is `application/octet-stream` with a known Content-Length.

The ESP32 reads and decodes packets incrementally and writes each decoded frame to I2S while the HTTP response is still arriving. This removes the full WAV allocation on the ESP32 and overlaps network transfer with playback. The gateway currently finishes Piper synthesis before encoding the Opus response; live text-to-speech generation and encoding are a later step.

The existing WAV result endpoints remain available for compatibility. The current firmware uses the Opus result endpoint for assistant replies.
