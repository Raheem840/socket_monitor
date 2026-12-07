# Socket Monitor (ESP32 + Custom PZEM-004T v3.0 Chip)

A home-appliance-aware AC socket power monitor built with **ESP-IDF** (`v6.0.2`) and a custom Wokwi WebAssembly chip (`pzem004t.chip.c` -> `pzem004t.chip.wasm`). It simulates 230 V / 50 Hz household load cycles across **Low (`L`)**, **Medium (`M`)**, and **High (`H`)** consumption and displays real-time energy metrics, a 2-hour consumption projection, a live lower-row analog-style waveform trace, a 5-LED bar graph, and a common-cathode RGB LED indicator.

## What This Project Is About & Why It Is a Learning Project

This project started as an embedded systems and firmware engineering exercise around **ESP32 (`ESP-IDF v6.0.2`)**, **Modbus RTU serial framing**, **HD44780 CGRAM custom glyphs**, and **Wokwi custom chip simulation**—iterating through real hardware/simulation debugging along the way:

- **Modbus RTU & UART2 Framing:** Implementing a 25-byte Modbus RTU response parser with CRC-16 verification over `UART_NUM_2` (`GPIO17` TX / `GPIO16` RX at `9600` baud) and debugging `UART read_len=0` vs. valid 25-byte frames.
- **Appliance-Aware Load Modeling:** Simulating realistic household appliance profiles (low standby/fridge idle, medium workstation/TV/wash cycles, and high-power kettle heating bursts) with accelerated simulation time integration so `kWh` and 2-hour consumption projections behave realistically during testing.
- **Custom LCD Waveform & Status UI:** Programming 8 CGRAM slots (`0`–`7`) on a 16x2 LCD to render a scrolling analog-style signal trace alongside cumulative `kWh`, projected 2-hour consumption, frequency (`Hz`), and `L`/`M`/`H` load classification.
- **Hardware Polarity & Tooling Pitfalls:** Catching and fixing Wokwi common-cathode RGB LED polarity (`"common": "cathode"`), avoiding `snprintf` format-truncation warnings under `-Werror=format-truncation=`, and configuring VS Code IntelliSense for Xtensa (`xtensa-esp32-elf-gcc`) instead of host x86 GCC.

## Simulation Preview

![Wokwi Socket Monitor Simulation](/wokwi_sim.png)

## How It Works

1. **Custom PZEM-004T Chip (`pzem004t.chip.c` -> `pzem004t.chip.wasm`):**
   - Listens on UART for Modbus RTU read-input-registers requests (`01 04 00 00 00 0A 0B 70`).
   - Updates simulated 230 V / 50 Hz voltage, current, active power (`W`), power factor (`PF`), and integrated energy (`Wh`) across realistic home appliance phases (`L`, `M`, `H`).
   - Sends back a 25-byte Modbus RTU frame with a valid CRC-16 checksum.

2. **ESP32 Firmware (`main/main.c` on ESP-IDF):**
   - Polls `UART_NUM_2` every second, validates the 25-byte frame header and CRC-16, and classifies load level:
     - **`L` (Low):** `< 250 W` -> **Green** RGB LED
     - **`M` (Medium):** `250 W` to `< 1200 W` -> **Blue** RGB LED
     - **`H` (High):** `>= 1200 W` or alarm -> **Red** RGB LED
   - Updates a 5-LED bar graph (`GPIO13`, `GPIO21`, `GPIO22`, `GPIO18`, `GPIO5`) scaled to `2500 W`.
   - Renders the 16x2 LCD (`RS=19`, `E=23`, `D4=4`, `D5=25`, `D6=26`, `D7=27`):
     - **Row 0:** Cumulative `kWh`, projected 2-hour consumption (`(power_w / 1000.0f) * 2.0f`), and load level (`L` / `M` / `H`).
     - **Row 1:** Live frequency (`Hz`) on the left and an 8-column live scrolling analog-style trace on the right built from CGRAM glyphs.

## Prerequisites & ESP-IDF Installation

1. **Install ESP-IDF (`v6.0.2`) and toolchain** using Espressif's **ESP-IDF Installation Manager (EIM)** or the official [ESP-IDF v6.0.2 Get Started Guide](https://docs.espressif.com/projects/esp-idf/en/v6.0.2/esp32/get-started/index.html):
   - **Linux (APT via EIM):**
     ```bash
     echo "deb [trusted=yes] [https://dl.espressif.com/dl/eim/apt/](https://dl.espressif.com/dl/eim/apt/) stable main" | sudo tee /etc/apt/sources.list.d/espressif.list
     sudo apt update
     sudo apt install eim
     eim
     ```
   - **Manual Git clone (`v6.0.2`):**
     ```bash
     git clone -b v6.0.2 --recursive [https://github.com/espressif/esp-idf.git](https://github.com/espressif/esp-idf.git) ~/esp/esp-idf
     cd ~/esp/esp-idf
     ./install.sh esp32
     ```

2. **Export the ESP-IDF environment** in each terminal session before building or flashing:
   ```bash
   . $HOME/esp/esp-idf/export.sh

**Install Wokwi CLI & VS Code Extension (for simulation):**

***Install wokwi-cli (v0.29.1+) and ensure its directory is in PATH:***

```bash
    curl -L [https://wokwi.com/ci/install.sh](https://wokwi.com/ci/install.sh) | sh
   . export PATH="$HOME/bin:$PATH"

**Install the Wokwi Simulator extension in VS Code to open and run diagram.json.**

Compile Chip, Build Firmware & Run Simulation
1. Compile Custom Chip to WebAssembly
```bash
    . wokwi-cli chip compile pzem004t.chip.c -o pzem004t.chip.wasm

2. Build (and Optionally Flash) with ESP-IDF
```bash
    idf.py set-target esp32
.   idf.py build
To flash to real ESP32 hardware (replace /dev/ttyUSB0 with your serial port):

```bash
. idf.py -p /dev/ttyUSB0 flash monitor
