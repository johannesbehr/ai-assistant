# Konfiguration

## Umgebungsvariablen in .env

Compose lädt die Datei `.env` in den Gateway-Container. Eine Vorlage liegt in `.env.example`.

| Variable | Zweck | Standard / Hinweis |
|---|---|---|
| `ADMIN_USER` | Benutzername für HTTP-Basic-Authentifizierung der Admin-Oberfläche und geschützten API-Endpunkte | In `.env` selbst festlegen |
| `ADMIN_PASSWORD` | Passwort für die Admin-Oberfläche und geschützten API-Endpunkte | Ein starkes, individuelles Passwort verwenden |
| `OPENAI_API_KEY` | Optionaler OpenAI-API-Schlüssel für die initiale Gateway-Konfiguration | Leer lassen, wenn der Schlüssel später in der Admin-Oberfläche eingetragen wird |
| `OPENAI_MODEL` | Modellname für die initiale Konfiguration | `gpt-4.1-mini` |

Die Werte in `.env` sind lokal und dürfen nicht ins Repository eingecheckt werden.

## Provider und Modell

Die Administrationsoberfläche ist über die Gateway-Root-URL erreichbar und mit HTTP Basic geschützt. Dort lassen sich Provider und Modell auswählen und der jeweilige API-Schlüssel hinterlegen.

Unterstützte Provider im Gateway-Code:

- **OpenAI** – verwendet den OpenAI-API-Endpunkt.
- **Gemini** – verwendet die OpenAI-kompatible Gemini-API-Adresse.

Die aktive Provider-Auswahl, der Modellname und die Schlüssel werden in `/data/config.json` gespeichert. Im Compose-Setup entspricht das dem Host-Verzeichnis `./data/config.json`. Die Datei wird vom Gateway mit restriktiven Dateirechten geschrieben und gehört nicht in Git oder in öffentliche Backups.

## Whisper

Das Modell wird in `docker-compose.yml` über `WHISPER_MODEL` festgelegt. Aktuell ist `base` eingestellt. `HF_HOME=/models` definiert den Cache-Pfad; im Compose-Setup ist dieser an `./models` auf dem Host gebunden.

## Piper

Piper liest das Stimmenmodell aus dem Containerpfad `/data`. Das aktuelle Dockerfile startet mit:

`/data/de_DE-thorsten_cc0-medium.onnx`

Das Host-Verzeichnis `./piper/voices` wird auf `/data` gemountet. Das Stimmenmodell und zugehörige Dateien müssen dort lokal vorhanden sein. Änderungen an Stimme oder Modell erfordern eine Anpassung des Piper-Dockerfiles bzw. des Startbefehls.

## Interne URLs und Ports

Compose setzt im Gateway:

- `WHISPER_URL=http://ai-whisper:8000`
- `PIPER_URL=http://ai-piper:5000`

Whisper und Piper sind zusätzlich nur auf `127.0.0.1` des Hosts veröffentlicht. Das Gateway ist lokal auf Port 8080 erreichbar und stellt Port 8090 für den LAN-Zugriff bereit.

## Geheimnisse und Daten

Keine echten API-Schlüssel, Passwörter, persönlichen Hostdetails oder vollständigen Live-Konfigurationsdateien in Dokumentation oder Git einfügen. `.env` und `data/config.json` sind deployment-spezifisch.
