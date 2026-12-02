# Timo's Spotify-Remote 🎧

A small Spotify remote control for the **C3-Mini** (ESP32-C3) with the **0.66" OLED shield (64x48)** – built for the Carenuity Home Challenge (Level 3).

by Timo Klug · Electrical Engineering Student at THWS

## Features
- Web remote in the browser (phone or laptop): album cover, title, artist, progress bar, play/pause, previous/next and volume
- OLED display: title and artist as scrolling text, progress bar, play/pause icon and time
- BOOT button on the board: play/pause
- Wi-Fi setup via WiFiManager (access point `Timo-Spotify`)
- No credentials in the firmware: Spotify Client ID/Secret are entered in the browser and stored on the device

## Hardware
- C3-Mini (ESP32-C3)
- LOLIN OLED shield 0.66" (SSD1306, 64x48, I2C: SDA = GPIO8, SCL = GPIO10)

## Setup
1. Flash the firmware (e.g. via the Carenuity Solution Builder).
2. Connect to the Wi-Fi `Timo-Spotify` and enter your home network.
3. The display shows the IP address – open it in your browser.
4. Create an app on [developer.spotify.com/dashboard](https://developer.spotify.com/dashboard) with the Redirect URI `http://127.0.0.1:8888/callback` (API: Web API).
5. Enter Client ID and Client Secret on the board's web page and log in to Spotify.
6. After the login a page that does not load opens (`127.0.0.1:8888/callback?code=...`) – copy the full address and paste it on the board's page.
7. Start music on any device – done!

Holding the BOOT button for 3 seconds at startup resets the Wi-Fi settings.

**Requires Spotify Premium.**

## Build it yourself (Arduino IDE)
- Board package: **esp32 by Espressif Systems** (tested with 3.3.13), board **LOLIN C3 Mini**, *USB CDC On Boot: Enabled*
- Libraries: **WiFiManager** (tzapu), **ArduinoJson** (Benoit Blanchon, v7), **Adafruit SSD1306** + **Adafruit GFX**
- Song data: [Spotify Web API](https://developer.spotify.com/documentation/web-api)
