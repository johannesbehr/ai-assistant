# Installation

Diese Anleitung beschreibt eine grundlegende Installation des AI Assistant auf einem Linux-Host mit Docker Engine und Docker Compose.

## Voraussetzungen

- Docker Engine und Docker Compose Plugin
- Git
- Ein vorhandenes Docker-Netzwerk namens `web`, wenn das Gateway über eine bestehende nginx-Instanz erreichbar sein soll
- Ausreichend Speicherplatz für das Whisper-Modell und die Piper-Sprachdateien

## Repository bereitstellen

Repository klonen und in das Projektverzeichnis wechseln:

```bash
git clone https://github.com/johannesbehr/ai-assistant.git
cd ai-assistant
```

## Lokale Konfiguration anlegen

Die Beispielkonfiguration kopieren und Zugangsdaten lokal eintragen:

```bash
cp .env.example .env
chmod 600 .env
```

Die Variablen in `.env` sind in [configuration.md](configuration.md) beschrieben. Verwende ein eigenes Administrationspasswort und trage bei Bedarf einen OpenAI-API-Schlüssel ein. API-Schlüssel niemals in Git committen.

## Persistente Verzeichnisse

Compose verwendet lokale Verzeichnisse für persistente Daten und Modelle. Sie werden bei Bedarf durch Docker bzw. die Dienste angelegt:

- `./data` – Gateway-Konfiguration, insbesondere `config.json`
- `./models` – heruntergeladene Whisper-Modell-Dateien
- `./piper/voices` – Piper-Stimmenmodell und zugehörige Dateien

Die Verzeichnisse mit Laufzeitdaten und Geheimnissen werden durch `.gitignore` vom Repository ausgeschlossen.

## Start

Das externe Docker-Netzwerk `web` muss existieren, wenn es in Compose als externes Netzwerk verwendet wird. Falls es noch nicht angelegt ist:

```bash
docker network create web
```

Dienste bauen und starten:

```bash
docker compose up -d --build
docker compose ps
docker compose logs -f --tail=50
```

Whisper lädt das konfigurierte Modell beim ersten Start herunter; dieser Vorgang kann abhängig von der Internetverbindung einige Zeit dauern.

## Zugriff und Funktionstest

- Lokal auf dem Host: `http://127.0.0.1:8080`
- Im LAN: `http://homeserver:8090` (ersetze `homeserver` durch den Hostnamen deines Servers)
- Healthcheck: `http://127.0.0.1:8080/health`

Die Administrationsoberfläche ist mit HTTP Basic geschützt. Anmeldedaten werden über `.env` gesetzt. Nach dem Aufruf kannst du Provider, Modell und API-Schlüssel in der Oberfläche konfigurieren und die Verbindung testen.

Für den externen Zugriff sollte nginx als Reverse Proxy mit HTTPS verwendet werden. Ein Beispiel für einen nginx-Location-Block liegt unter `deploy/nginx/assistant-location.conf.example`. Passe ihn an die bestehende nginx-Konfiguration und den verwendeten Docker-Netzwerknamen an.

## Aktualisieren

Quellcode-Änderungen aus Git übernehmen und Container neu bauen:

```bash
git pull
docker compose up -d --build
```

Vor dem Aktualisieren wichtige lokale Konfigurationen und Laufzeitdaten sichern.

## Wichtige Hinweise

- `.env`, API-Schlüssel, Passwörter und `data/config.json` nicht committen.
- Port 8090 ist für den Zugriff im lokalen Netzwerk vorgesehen. Stelle ihn nicht ungeprüft im Router ins Internet frei.
- Whisper- und Piper-Ports sind nur auf localhost gebunden; das Gateway kommuniziert intern über das Docker-Netzwerk.
- Prüfe bei Problemen die Healthchecks und Logs der drei Container.
