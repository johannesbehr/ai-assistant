# ESP32-Audio-Kit firmware

PlatformIO-Projekt für das **Ai-Thinker ESP32-Audio-Kit V2.2 mit ESP32-A1S**.

## Entwicklungsumgebung

- Visual Studio Code
- PlatformIO IDE
- Arduino Framework
- PlatformIO-Boardprofil: `esp32dev` (generisches ESP32 Dev Module)

## Projektstruktur

```text
esp32/
├── platformio.ini
├── include/
│   └── board_config.h
├── src/
│   └── main.cpp
├── lib/
└── test/
```

## Audio-Hardware

Die Pinbelegung wurde aus dem zuvor funktionierenden ESP-ADF-Projekt übernommen. Dessen `sdkconfig` enthält:

- `CONFIG_AI_THINKER_ESP32_A1S_ES8388_VARIANT_5=y`
- `CONFIG_AI_THINKER_ESP32_A1S_ES8388_BUTTON_KEY_GPIO=y`
- `CONFIG_AI_THINKER_ESP32_A1S_AUDIO_KIT_USING_SDCARD=y`

Daraus ergibt sich für Variante 5:

| Signal | GPIO |
|---|---:|
| I2C SDA | 33 |
| I2C SCL | 32 |
| I2S MCLK | 0 |
| I2S BCLK | 27 |
| I2S WS/LRCK | 25 |
| I2S Daten zum Codec | 26 |
| I2S Daten vom Codec | 35 |
| Audioverstärker Enable | 21 |

Die Firmware nutzt zunächst die Arduino-AudioKit-HAL-Bibliothek, um ES8388 und I2S zu initialisieren. Die SD-Karte bleibt im ersten Test deaktiviert.

## Erster Audiotest: 440-Hz-Ton

1. Diesen Ordner `esp32` in VS Code als PlatformIO-Projekt öffnen.
2. Lautsprecher wie bisher an den Lautsprecherausgang anschließen.
3. Build ausführen und Firmware hochladen.
4. Serial Monitor mit 115200 Baud öffnen.

Nach erfolgreicher Initialisierung spielt der ESP32 wiederholt einen kurzen 440-Hz-Sinus-Ton. Der Pegel ist absichtlich niedrig eingestellt (Codec-Lautstärke 20 %, geringe digitale Amplitude).

Wenn nichts zu hören ist, bitte die vollständige serielle Ausgabe posten. Die Lautstärke nicht sofort erhöhen.

## Hinweise

- Die AudioKit-HAL-Bibliothek ist ein älteres, getestetes Arduino-Port der Audio-HAL. Sie wird upstream nicht mehr aktiv gepflegt; für diesen ersten Hardwaretest wird sie bewusst als möglichst kleiner Zwischenschritt verwendet.
- Das ursprüngliche MP3/SD-Projekt basiert auf ESP-ADF. Es wird nicht in dieses Arduino-Projekt hineinkopiert.
- Die Mikrofonaufnahme und WLAN-Anbindung kommen erst nach erfolgreichem Tonausgang hinzu.

## Geplante Gateway-Kommunikation (Voice-Jobs)

Die neue Gateway-Schnittstelle wird schrittweise in die Firmware integriert. Das bisherige synchrone `POST /voice` bleibt aus Kompatibilitätsgründen erhalten.

Der neue Ablauf ist serverzentriert:

1. Die Firmware sendet die Aufnahme als Multipart-Datei an `POST /voice/jobs`.
2. Der Server antwortet sofort mit `job_id`, `session_id` und dem ersten Warte-Audio-Ereignis.
3. Die Firmware fragt `GET /voice/jobs/{job_id}?after={sequence}` ab. Neue Ereignisse werden über ihre fortlaufende Sequenznummer geliefert.
4. Ein Warte-Audio wird nur abgespielt, wenn es vollständig geladen ist und gerade kein anderes Audio läuft. Die WAV-Datei kommt von `GET /voice/wait-sounds/{name}`.
5. Sobald der Job abgeschlossen ist, holt die Firmware die Antwort über `GET /voice/jobs/{job_id}/result/stream`.

Alle Endpunkte außer `/health` verwenden dieselbe HTTP-Basic-Authentifizierung wie die bisherige Schnittstelle.

Der Server verfügt über 50 unterschiedliche deutsche Warteansagen (freundlich, sachlich und gelegentlich humorvoll). Er wählt pro Auftrag zufällig eine Ansage aus und vermeidet Wiederholungen innerhalb desselben Auftrags. Die WAV-Dateien werden serverseitig mit Piper erzeugt und im Gateway-Datenverzeichnis `/data/wait-sounds` abgelegt. Eine Hintergrundroutine ergänzt während längerer Verarbeitung etwa alle zwölf Sekunden eine weitere Ansage. Dadurch muss der ESP32 weder Sprachmodelle noch Textbausteine oder KI-Logik enthalten.

**Streaming-Ausbaustufe:** Der Result-Endpunkt überträgt die fertige WAV-Datei bereits in kleinen HTTP-Blöcken. Die eigentliche Sprachausgabe wird derzeit noch vollständig auf dem Server synthetisiert. Als nächster Schritt soll die Firmware WAV-Daten inkrementell abspielen; anschließend kann auch die TTS-Erzeugung selbst auf echtes Live-Streaming umgestellt werden.

## Aktueller Stand: asynchrone Voice-Jobs

Die Firmware verwendet jetzt `POST /voice/jobs` statt des synchronen `/voice`-Aufrufs:

- Aufnahme wird als WAV hochgeladen; der Server antwortet mit Job-ID und Session-ID.
- Die Firmware fragt den Job alle 900 ms ab und spielt neue Warte-Audio-Ereignisse in Sequenzreihenfolge.
- Der Server wählt aus 50 vorab generierten Warteansagen zufällig aus und ergänzt bei längerer Verarbeitung ungefähr alle zwölf Sekunden eine weitere Ansage.
- Das Gateway protokolliert die Dauer von Whisper, KI-Aufruf und Piper getrennt, damit Verzögerungen gezielt eingegrenzt werden können.
- Nach Abschluss lädt sie die Antwort über `/voice/jobs/{job_id}/result/stream`.
- Warte-Audios werden auf dem Server mit Piper erzeugt und über die authentifizierte Schnittstelle geladen.

**Wichtige Einschränkung dieser ersten Integrationsstufe:** Die Firmware puffert jedes einzelne WAV noch vollständig im PSRAM (maximal 2 MiB), bevor sie es abspielt. Der HTTP-Endpunkt liefert die Antwort zwar in Blöcken, aber die Firmware nutzt noch keinen echten Audio-Ringpuffer. Die Aufnahme bleibt ebenfalls im PSRAM, damit sie nach dem Loslassen der Aufnahmetaste übertragen werden kann. Als nächster Optimierungsschritt folgt inkrementelle Wiedergabe mit kleinem Ringpuffer und danach echtes TTS-Streaming.
