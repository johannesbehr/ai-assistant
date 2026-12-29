# AI Assistant

Ein selbst gehosteter, deutschsprachiger KI-Sprachassistent auf Basis von Docker Compose. Das Projekt verbindet Sprachaufnahme und Spracherkennung mit einem konfigurierbaren KI-Anbieter und Sprachausgabe.

## Komponenten

- **Gateway** – FastAPI-Backend mit Chat-/Audio-API und browserbasierter Administrationsoberfläche.
- **Whisper** – Speech-to-Text (STT), standardmäßig mit dem Modell `base`.
- **Piper** – Text-to-Speech (TTS), aktuell mit der Stimme `de_DE-thorsten_cc0-medium`.
- **Docker Compose** – baut und startet die drei Dienste.

Die Python-Abhängigkeiten werden direkt in den jeweiligen Dockerfiles installiert. Es gibt keine separaten `requirements.txt`-Dateien. Das Piper-Dockerfile ist für den verwendeten Build erforderlich.

## Repository-Struktur

```text
ai-assistant/
├── gateway/
│   ├── main.py
│   ├── admin.html
│   └── Dockerfile
├── whisper/
│   ├── main.py
│   └── Dockerfile
├── piper/
│   └── Dockerfile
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

## Installation und Konfiguration

Siehe [Installationsanleitung](docs/installation.md) und [Konfigurationsübersicht](docs/configuration.md).

## Sicherheit und Laufzeitdaten

- `.env`, API-Schlüssel, Zugangsdaten und `data/config.json` gehören nicht in Git.
- Modell-Dateien, Piper-Stimmen und persistente Anwendungsdaten liegen lokal auf dem Docker-Host.
- Whisper und Piper werden nur an localhost veröffentlicht; das Gateway ist zusätzlich auf Port 8090 für den Zugriff im LAN erreichbar.
- Für den externen Zugriff sollte das Gateway über die vorhandene nginx-/HTTPS-Konfiguration bereitgestellt und nicht direkt ins Internet exponiert werden.

## Projektstatus

Das Repository enthält den aktuellen Quellcode und die Docker-Build-/Deployment-Grundlage. Konfigurationsdateien und Laufzeitdaten bleiben deployment-spezifisch und werden nicht versioniert.
