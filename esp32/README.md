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
