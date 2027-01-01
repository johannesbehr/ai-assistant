# Architecture

## Request flow

1. Browser admin page records microphone audio or accepts text input.
2. Gateway receives audio at `/voice` or text at `/chat`.
3. For audio, gateway sends the recording to Whisper for German speech recognition.
4. Gateway sends transcript/text and conversation history to the configured AI provider.
5. Gateway sends the generated answer to Piper for speech synthesis.
6. Browser receives the answer and audio for playback.

## Docker services

- `gateway`: API and browser admin UI; exposed behind nginx.
- `ai-whisper`: internal speech-to-text endpoint.
- `ai-piper`: internal text-to-speech endpoint.

The gateway communicates with speech services over the Docker network. Provider keys and admin credentials belong in local environment/config files, never in source control.


## Model tools

The gateway exposes server-side tools to the configured model using OpenAI-compatible function calling. The initial tools are:

- `get_datetime` for the local date and time in `Europe/Berlin`.
- `get_weather` for Braunschweig-Ölper using Open-Meteo.
- `get_news` for current Tagesschau RSS headlines.

The model may request one or more tools during a response. The gateway executes each request, adds the result to the conversation, and asks the model to formulate the final answer. The ESP32 API remains unchanged.
