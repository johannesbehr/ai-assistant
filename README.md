# AI Assistant

A self-hosted German-speaking AI voice assistant built with Docker Compose.

## Components

- **Gateway** – FastAPI backend, chat sessions, provider configuration, text/audio API and admin UI.
- **Whisper** – speech-to-text (STT) service.
- **Piper** – text-to-speech (TTS) service.
- **Docker Compose** – runs the services together.

## Repository layout

```text
ai-assistant/
├── gateway/
│   ├── main.py
│   ├── admin.html
│   ├── Dockerfile
│   └── requirements.txt
├── whisper/
│   ├── main.py
│   ├── Dockerfile
│   └── requirements.txt
├── piper/
│   └── Dockerfile                 # only if a custom image/build is maintained
├── deploy/
│   └── nginx/
│       └── assistant-location.conf.example
├── docs/
│   ├── installation.md
│   ├── configuration.md
│   └── architecture.md
├── .env.example
├── .gitignore
├── docker-compose.yml
└── README.md
```

Keep deployment-specific secrets and persistent runtime data outside Git.

## Status

The assistant currently runs on a private Docker host. Repository contents are being organized from the working installation; repository docs will be updated as the setup is transferred.
