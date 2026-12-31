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
├── platformio.ini       # PlatformIO-Konfiguration
├── include/
│   └── board_config.h   # Board- und Hardware-Konfiguration
├── src/
│   └── main.cpp         # Firmware-Einstiegspunkt
├── lib/                 # Eigene, projektspezifische Bibliotheken
└── test/                # PlatformIO-Tests
```

## Erster Test

1. Diesen Ordner `esp32` in VS Code als Projekt öffnen.
2. In PlatformIO das Environment `esp32-audio-kit` auswählen.
3. Das Board per USB-UART mit dem PC verbinden.
4. Den passenden COM-Port in `platformio.ini` eintragen, falls die automatische Erkennung nicht funktioniert.
5. Zunächst **Build** ausführen, anschließend **Upload**.
6. Den Serial Monitor mit 115200 Baud öffnen.

Die erste Firmware testet nur den ESP32 und die serielle Verbindung. Audio-Codec, Mikrofon und Lautsprecher werden anschließend separat ergänzt.

## Hardwarehinweise

Die ESP32-Audio-Kit-Revisionen und deren Pinbelegungen müssen vor der Audioinitialisierung eindeutig abgeglichen werden. Deshalb enthält diese Grundstruktur absichtlich noch keine geratenen I2S-, I2C- oder Codec-Pins.

Bitte vor dem Audio-Test die Beschriftung des Audio-Codecs und die DIP-Schalterstellung dokumentieren.
