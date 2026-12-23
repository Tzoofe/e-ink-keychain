# E-ink Keychain

A tiny e-paper display you can update from your phone. Pick a photo or an animated GIF in the browser, and the ESP32 shows it on a 2.13" black-and-white e-ink screen. A still image stays on the screen with no power at all.

## Features

- **Upload from any browser**: the ESP32 hosts its own web page over Wi-Fi, so no app or computer is needed.
- **JPG, PNG and animated GIF**: GIFs play frame by frame using the panel's fast partial refresh.
- **Image tuning**: Floyd-Steinberg dithering, brightness threshold, invert, and fit, fill or stretch.
- **Portrait mode**: tall images are rotated automatically so they read upright when the screen is turned on its side.
- **Works anywhere**: joins your Wi-Fi, or creates its own `EPaper` hotspot when no network is set.
- **Up to 300 animation frames**, stored in the ESP32-S3's PSRAM.

## Hardware

| Part | Details |
|------|---------|
| Board | Waveshare ESP32-S3-LCD-1.47B (ESP32-S3R8, 16 MB flash, 8 MB PSRAM) |
| Display | WeAct Studio 2.13" e-paper, 250×122, SSD1680 driver |

### Wiring

| E-paper | ESP32-S3 |
|---------|----------|
| VCC | 3V3 |
| GND | GND |
| SDA (MOSI) | GPIO 5 |
| SCL (SCK) | GPIO 4 |
| CS | GPIO 6 |
| D/C | GPIO 7 |
| RES | GPIO 8 |
| BUSY | GPIO 9 |

GPIO 4–9 are free header pins and don't overlap the onboard LCD, SD card, RGB LED or IMU.

## How it works

1. The browser decodes the image, including every GIF frame, and scales it to 250×122.
2. It converts each frame to 1-bit black and white, with dithering, and packs the frames into a small binary payload.
3. The ESP32 receives the payload, stores the frames in PSRAM and draws them with [GxEPD2](https://github.com/ZinggJM/GxEPD2).
4. A still image gets a full refresh, then the display hibernates. An animation loops with partial refreshes, plus a full refresh every 30 frames to clear ghosting.

## Getting started

Requires [PlatformIO](https://platformio.org/).

```bash
cp include/secrets.example.h include/secrets.h   # optional: add your 2.4 GHz Wi-Fi
pio run -t upload
pio device monitor
```

On boot the screen shows the address to open. In hotspot mode, join `EPaper` (password `epaper123`) and go to `http://192.168.4.1`.

## Project structure

```
platformio.ini            Board, PSRAM and library setup
src/main.cpp              Wi-Fi, web server, frame storage and display playback
src/page.h                Upload page: GIF decoder, dithering, rotation and packing
include/secrets.example.h Wi-Fi settings template
```

## Built with

- Arduino framework on the ESP32-S3
- [GxEPD2](https://github.com/ZinggJM/GxEPD2) and [Adafruit GFX](https://github.com/adafruit/Adafruit-GFX-Library)
- Plain HTML, CSS and JavaScript, with no external dependencies
