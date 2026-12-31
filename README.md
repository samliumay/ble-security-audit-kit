# BLE Security Audit Kit

Dual-MCU embedded auditor (**STM32F407G-DISC1 + ESP32-WROOM-32D + 0.96" SSD1306 OLED**) that passively scores ambient Bluetooth Low Energy exposure and runs operator-armed read-only GATT security checks (**Grade A to F**), paired with a Linux BlueZ simulated IoT target and live browser dashboard.

**Status:** Hardware-tested proof of concept (verified on USB bench and 5 V battery power with `DRP:0 CRC:0` UART framing, 17/17 host ASan/UBSan test groups passing, and live `LAB-UNSAFE` / `LAB-SAFE` runs). SPI2 FatFs micro-SD logging (`-DUSE_FATFS`) and the 18650/MT3608 battery chain are implemented in firmware as optional extensions.

> **Defensive scope only.** Mode 1 is strictly passive (`setActiveScan(false)`, `setMaxResults(0)`, zero `SCAN_REQ` packets) and hashes observed MAC addresses on-chip with a 16-byte hardware-RNG RAM salt rotated every 60 s. Mode 2 performs unauthenticated read-only GATT probes only on the single target selected via physical button press or explicitly added to the ESP32 NVS allowlist. No spoofing, cloning, HID injection, or MITM relay exists in this repository.

## Hardware Wiring & Architecture

![BLE Security Audit Kit Hardware Wiring and System Architecture](assets/wiring_diagram.png)

All signals run at **3.3 V logic** (no level shifter needed). See [`HARDWARE_WIRING_AND_BRINGUP.md`](HARDWARE_WIRING_AND_BRINGUP.md) for power-chain safety rules and stage-by-stage bring-up, and [`stm32_host/CUBEMX_CONFIG.md`](stm32_host/CUBEMX_CONFIG.md) for STM32 clock and peripheral settings.

### Verified Pin Mapping

| Bus / Signal | STM32F407G-DISC1 | ESP32-WROOM-32D | Peripheral | Notes |
|---|---|---|---|---|
| UART Host TX -> Node RX | `PA2` (`USART2_TX`) | `GPIO16` (`RX2`) | — | 115200 8N1 (`$CMD,MODE,...`) |
| UART Node TX -> Host RX | `PA3` (`USART2_RX`) | `GPIO17` (`TX2`) | — | 115200 8N1 (`$TEL,...`), `PA3` is 5 V-tolerant |
| OLED I2C Clock | `PA8` (`I2C3_SCL`) | — | OLED `SCL` | 400 kHz, open-drain (avoids `I2C1` DAC) |
| OLED I2C Data | `PC9` (`I2C3_SDA`) | — | OLED `SDA` | 400 kHz, addr `0x3C`, onboard pull-ups |
| OLED Power (3.3 V) | — | `3V3` (1 A LDO) | OLED `VCC` | Do not use DISC1 `3V` (150 mA limit) |
| Common Ground | `GND` | `GND` | OLED / SD `GND` | Mandatory shared reference |
| Battery ADC Sense | `PA1` (`ADC1_IN1`) | — | 10k/10k divider | Jumper `PA1 -> GND` on USB bench (`<= 1.5 V` bypass) |
| Operator Controls | `PA0` (User Btn) | `GPIO0` (`BOOT`) | Onboard | `BOOT`: select target; `PA0`: page / 2 s arm |
| Status LEDs | `PD12`–`PD15` | — | Onboard | Green IDLE, Orange AUDIT, Red SEC-CHK, Blue ACT/fault |
| micro-SD *(optional)* | `PB13/14/15`, `PB12` | — | SD `SCK/MISO/MOSI/CS` | SPI2 10.5 MHz, `-DUSE_FATFS` (Stage 4) |

## Grading & Simulated Lab Target

Mode 1 scores ambient exposure (0–100) from connectable ratio, advertised service UUIDs, and nearby RSSI density. Mode 2 connects as an unauthenticated Central (`bonding=false`, `mitm=false`, `sc=false`) and grades readable characteristics. The bundled simulator [`tools/ble_lab_peripheral.py`](tools/ble_lab_peripheral.py) exposes Battery `0x180F`/`0x2A19` and Smart Lock `0xFFF0`/`0xFFF1` on Linux BlueZ `hci0` alongside a live dashboard at `http://127.0.0.1:8765`:

| Target Mode | Advertised Name | BlueZ GATT Flags | Verdict | OLED Grade |
|---|---|---|---|---|
| `--mode unsafe` | `LAB-UNSAFE` | `read` | `WARN_CLEARTEXT` | **Grade F** (`Open: Battery:77%`) |
| `--mode weak` | `LAB-WEAK` | `encrypt-read` | `WARN_JUST_WORKS` | **Grade C** (`Just Works (no MITM)`) |
| `--mode safe` | `LAB-SAFE` | `encrypt-authenticated-read` | `PASS_COMPLIANT` | **Grade A** (`Unauth read blocked`) |
| *(no custom chars)* | — | Standard GAP/GATT only | `INFO_NO_CHARS` | **Grade B** (`Minimal exposure`) |

### UART2 Wire Protocol (`115200 8N1`, CRC-8/SMBUS `poly=0x07`)

Frames use `$<BODY>*<HEX_CRC8>\n` and pass through a 4 KiB lock-free SPSC ring buffer on the STM32 (`DRP` and `CRC` counters render live on the OLED):

| Direction | Frame | Purpose |
|---|---|---|
| STM32 -> ESP32 | `$CMD,MODE,<0\|1\|2>*XX` | Set mode (`0=IDLE`, `1=PASSIVE_AUDIT`, `2=GATT_SEC_CHECK`) |
| ESP32 -> STM32 | `$TEL,AUDIT,<seen>,<conn>,<uuids>,<rssi>*XX` | 1 Hz anonymized exposure counters |
| ESP32 -> STM32 | `$TEL,DEV,<idx>,<cnt>,<sel>,<rssi>,<conn>,<lbl>*XX` | Stable 4-slot nearby device list (`OPN`/`BCN`) |
| ESP32 -> STM32 | `$TEL,GATT,<verdict>,<handle>,<sec>,<detail>*XX` | Consolidated Mode 2 probe verdict |
| ESP32 -> STM32 | `$TEL,STAT,<mode>,<uptime_s>*XX` | 2 Hz heartbeat and radio uptime |

## Build, Test & Run

Requires `gcc` (with ASan/UBSan) for host tests, [PlatformIO Core](https://platformio.org/) (`pio`) for firmware builds, and Python 3 + BlueZ (`python3-dbus`, `python3-gi`) on Linux for the lab target.

### 1. Host Unit & Integration Tests (No Hardware Needed)

```sh
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Istm32_host/Core/Inc \
  stm32_host/Core/Src/protocol.c \
  stm32_host/Core/Src/uart_ringbuf.c \
  stm32_host/Core/Src/sd_logger.c \
  stm32_host/tests/test_host_modules.c \
  -o /tmp/test_host_modules && /tmp/test_host_modules

gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Istm32_host/tests/mocks -Istm32_host/Core/Inc \
  stm32_host/Core/Src/app_main.c \
  stm32_host/Core/Src/protocol.c \
  stm32_host/Core/Src/uart_ringbuf.c \
  stm32_host/Core/Src/sd_logger.c \
  stm32_host/Core/Src/ssd1306_i2c3.c \
  stm32_host/Core/Src/ui_dashboard.c \
  stm32_host/tests/test_app_ui.c \
  -o /tmp/test_app_ui && /tmp/test_app_ui
```

### 2. Build & Flash Firmware

```sh
# STM32F407G-DISC1 host (8 MHz HSE, ST-LINK/V2.1)
pio run -d stm32_host -e disco_f407vg
pio run -d stm32_host -e disco_f407vg -t upload

# ESP32-WROOM-32D BLE front-end (NimBLE 1.4.x, USB-UART)
pio run -d esp32_ble_node -e esp32dev
pio run -d esp32_ble_node -e esp32dev -t upload
```

### 3. Run the Simulated IoT Target

```sh
python3 -u tools/ble_lab_peripheral.py --mode unsafe   # or --mode weak | --mode safe
```

Open `http://127.0.0.1:8765`, press **ESP32 `BOOT`** (`GPIO0`) to select `LAB-UNSAFE` or `LAB-SAFE` on the OLED, and hold **STM32 `PA0`** for 2 s to run Mode 2 (`SEC-CHK`). Short-press `PA0` to return to `NEARBY` or switch to `SUMMARY`.

## Repository Layout

- `stm32_host/`: STM32F407VG host firmware (C11 Cube HAL, CRC-8 parser, 4 KiB SPSC ring buffer, SSD1306 I2C3 driver, OLED dashboard, SD CSV logger, host tests).
- `esp32_ble_node/`: ESP32-WROOM-32D BLE front-end (C++ NimBLE 1.4.x, Mode 1 SHA-256 passive scanner, Mode 2 GATT probe, NVS allowlist, USB CLI).
- `tools/ble_lab_peripheral.py`: Linux BlueZ D-Bus simulated IoT target + loopback web dashboard.
- `assets/`: Pin-by-pin wiring diagram (`wiring_diagram.png` and vector `wiring_diagram.svg`).

## License

[MIT](LICENSE)
