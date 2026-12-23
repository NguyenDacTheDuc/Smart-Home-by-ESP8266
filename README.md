# 🏠 Smart Home

A smart home system built on the **ESP8266**. Lights and a fan are controlled from a phone over **MQTT**, and they also run on their own based on temperature, ambient light, hand claps and daily schedules.

The firmware is written in **C++** with the Arduino framework and **PlatformIO**. It has been wired up and tested on real hardware.

![C++](https://img.shields.io/badge/C++-00599C?logo=cplusplus&logoColor=white)
![ESP8266](https://img.shields.io/badge/ESP8266-E7352C?logo=espressif&logoColor=white)
![Arduino](https://img.shields.io/badge/Arduino-00878F?logo=arduino&logoColor=white)
![PlatformIO](https://img.shields.io/badge/PlatformIO-F5822A?logo=platformio&logoColor=white)
![MQTT](https://img.shields.io/badge/MQTT-660066?logo=mqtt&logoColor=white)

<!--
## Screenshots
Add photos to docs/screenshots/ and remove this comment, for example:
![Circuit](docs/screenshots/circuit.jpg)
![Phone dashboard](docs/screenshots/dashboard.jpg)
-->

## Features

- **Remote control** of the light and fan from a phone, with their real state reported back
- **Automatic fan**: turns on at 32 °C and off at 30 °C
- **Automatic light**: turns on when the room gets dark
- **Clap control**: two claps within one second toggle the light
- **Daily schedules** for the light and fan, set from the phone
- **Live data**: temperature, humidity, light level, time, latest event and online/offline status
- **Hardware test mode** that checks each component without Wi-Fi

## Architecture

```mermaid
flowchart LR
    S["DHT11, light sensor,<br/>KY-038, DS1302"] --> E[ESP8266]
    E --> L[LED]
    E --> R[Relay] --> F[Fan]
    E <-->|Wi-Fi / MQTT| B[(MQTT broker)]
    B <-->|MQTT| P[IoT MQTT Panel app]
```

## Hardware

| Component | Connection |
| --- | --- |
| LED (stands in for a room light) | D0 through a 220 Ω resistor |
| DHT11 temperature and humidity sensor | D3 |
| Relay module, switching a 5 V fan | D5 |
| KY-038 sound sensor (digital output) | D6 |
| DS1302 real-time clock | DAT → D4, CLK → D7, RST → D8 |
| Light-dependent resistor | A0, in a divider: 3.3 V – 10 kΩ – A0 – LDR – GND |

The relay and fan run on 5 V. Everything else runs on 3.3 V, and all grounds are connected.

## MQTT topics

All topics start with `smarthome/ndtduc/`.

| Topic | Direction | Payload |
| --- | --- | --- |
| `light/set`, `fan/set` | App → device | `ON`, `OFF`, `AUTO` |
| `light/schedule`, `fan/schedule` | App → device | `HH:MM-HH:MM` or `off` |
| `light`, `fan` | Device → app | `ON`, `OFF` |
| `light/mode`, `fan/mode` | Device → app | `AUTO`, `MANUAL` |
| `light/schedule/state`, `fan/schedule/state` | Device → app | The accepted schedule |
| `temp`, `hum`, `light_level` | Device → app | °C, %, %, every 10 seconds |
| `time`, `event` | Device → app | Current time, latest clap or schedule event |
| `status` | Device → app | `online`, `offline` (MQTT last will) |

A manual command, a clap or a schedule switches that device to manual mode. Send `AUTO` to return to automatic control.

## Technical highlights

- **Wi-Fi blocked by the ADC**: reading the analog pin on every loop stopped the ESP8266 from joining Wi-Fi. A minimal Wi-Fi sketch isolated the cause, and sampling five times per second fixed it.
- **One clap, many pulses**: the sound sensor fires several pulses per clap. An interrupt handler groups pulses less than 150 ms apart into a single clap.
- **No flickering at the thresholds**: the light and fan use separate on and off thresholds (hysteresis).
- **DS1302 driver**: a small class handles the 3-wire protocol. The clock is corrected over NTP when Wi-Fi is available.
- **Non-blocking loop**: automatic control keeps working while Wi-Fi is down, and the device reconnects by itself.

## Getting started

### Prerequisites
- VS Code with the PlatformIO IDE extension
- A NodeMCU ESP8266 board and the parts listed above
- A 2.4 GHz Wi-Fi network
- The IoT MQTT Panel app, or any other MQTT client

### 1. Clone

```bash
git clone https://github.com/NguyenDacTheDuc/Smart-Home-by-ESP8266.git
```

Open the folder in VS Code. PlatformIO installs the libraries on the first build.

### 2. Configure

Replace the sample values in `src/main.cpp` with your own, and choose your own topic prefix because the broker is public:

```cpp
const char *WIFI_SSID = "your-wifi-name";
const char *WIFI_PASS = "your-wifi-password";
#define TOPIC_BASE "smarthome/ndtduc"
```

`LDR_DARK` and `LDR_BRIGHT` depend on the room, so adjust them if the light switches at the wrong time.

### 3. Test the hardware

Set `HW_TEST` to `1`, upload, and open the Serial Monitor at 115200 baud. The LED and relay switch on a fixed rhythm while every sensor reading is printed once per second.

### 4. Run

Set `HW_TEST` back to `0` and upload. The Serial Monitor shows `[WIFI] Da ket noi` and `[MQTT] Da ket noi` once connected. Then connect the app to `broker.hivemq.com`, port `1883`, over TCP, and add panels for the topics above.

## Limitations

- The public broker has no authentication or encryption. Use a private broker with TLS for real use.
- Schedules are kept in memory and are lost when the board restarts.

## Acknowledgements

The firmware was developed with the help of AI tools. Wiring, sensor calibration and testing were done by hand on the real circuit.

## Author

[NguyenDacTheDuc](https://github.com/NguyenDacTheDuc)
