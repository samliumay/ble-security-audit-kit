# BLE Security Audit Kit

A portable, battery-powered, dual-MCU embedded tool (**STM32F407VG Discovery + ESP32-WROOM-32D + 0.96" SSD1306 OLED**) that passively audits ambient Bluetooth Low Energy exposure and performs operator-armed GATT security compliance checks (**Grade A–F**), paired with a Linux BlueZ simulated IoT target and live browser dashboard.

**Status:** Hardware-verified proof of concept (tested on external 5 V battery power with `DRP:0 CRC:0` UART framing, 17/17 host ASan/UBSan tests passing, and live `LAB-UNSAFE` / `LAB-SAFE` demonstrations). SPI2 FatFs micro-SD logging and the custom 18650/MT3608 battery divider are implemented and host-tested in firmware as optional hardware extensions.

> [!IMPORTANT]
> **Strictly defensive scope.** This kit is a compliance auditor, not an offensive toolkit. Mode 1 is strictly passive (`setActiveScan(false)`, zero `SCAN_REQ` frames) and anonymizes observed MAC addresses on-chip via salted SHA-256 rotated every 60 s. Mode 2 runs an unauthenticated read-only GATT check solely on the single target explicitly selected by the operator via physical button press (or manually added to the ESP32 NVS allowlist). No peripheral cloning, spoofing, HID keystroke injection, MITM proxy, or traffic relay is included.

## Why Build This Instead of Using a Phone BLE Scanner?

Generic mobile apps (such as nRF Connect) dump raw hexadecimal GATT tables onto a phone screen and leave interpretation to the user. This kit turns BLE misconfiguration auditing into a standalone, repeatable hardware instrument:

- **Instant visual verdict (`GRADE A–F`):** Translates GATT permission posture directly into actionable security grades (`Open: Battery:77% -> Enable LESC+MITM`, `Just Works (no MITM) -> Require Passkey`, or `Unauth read blocked -> GATT compliant!`) on a 128x64 OLED.
- **Privacy-by-construction passive scanning:** Runs `NimBLE` with `setMaxResults(0)` and a 16-byte hardware-RNG RAM salt rotated every 60 s so raw third-party MAC addresses never accumulate in RAM or cross the UART link.
- **Reproducible lab target included:** Ships with [`tools/ble_lab_peripheral.py`](tools/ble_lab_peripheral.py), a Linux BlueZ D-Bus peripheral that emulates a Smart Lock & Battery Sensor in three postures (`unsafe`, `weak`, `safe`) with a real-time web dashboard showing unauthenticated reads the instant they occur.

---

## System Architecture & Wiring

```mermaid
flowchart LR
    subgraph TARGET["Controlled Lab Target (Linux BlueZ hci0)"]
        BLE_P["ble_lab_peripheral.py<br/>Smart Lock (0xFFF0) + Battery (0x180F)"]
        WEB["Live IoT Dashboard<br/>http://127.0.0.1:8765"]
        BLE_P --> WEB
    end

    subgraph ESP["ESP32-WROOM-32D (BLE Radio Front-End)"]
        NIMBLE["NimBLE 1.4.3 Stack<br/>Mode 1: Passive Scan + SHA-256<br/>Mode 2: Unauth GATT Probe"]
        BOOT["BOOT Button (GPIO0)<br/>Scroll 4-Slot OLED Cursor"]
        UART_E["UART2<br/>GPIO16 RX / GPIO17 TX"]
        BOOT --> NIMBLE
        NIMBLE <--> UART_E
    end

    subgraph STM["STM32F407VG Discovery (Host Controller)"]
        UART_S["USART2 ISR<br/>PA2 TX / PA3 RX"]
        RING["4 KiB Lock-Free<br/>SPSC Ring Buffer"]
        FSM["Protocol Parser (CRC-8)<br/>Grade A-F + State Machine"]
        PA0["PA0 User Button<br/>Short: Page / 2s Hold: Mode 2"]
        I2C["I2C3 Master<br/>PA8 SCL / PC9 SDA"]
        UART_S --> RING --> FSM
        PA0 --> FSM
        FSM --> UART_S
        FSM --> I2C
    end

    OLED["0.96-in SSD1306 OLED<br/>128x64 (21x8 chars)<br/>NEARBY / SUMMARY / SEC-CHK"]

    BLE_P <== "2.4 GHz BLE (GAP / GATT)" ==> NIMBLE
    UART_E <== "UART 115200 8N1<br/>$-Framed ASCII + CRC-8/SMBUS" ==> UART_S
    I2C ==> OLED
```

### Verified Bench Pinout

All signals operate at **3.3 V logic** (no level shifter needed). See [`HARDWARE_WIRING_AND_BRINGUP.md`](HARDWARE_WIRING_AND_BRINGUP.md) for the complete bring-up checklist and power safety rules.

| Signal | STM32F407G-DISC1 | ESP32-WROOM-32D | SSD1306 OLED | Notes |
|---|---|---|---|---|
| UART Host TX → Node RX | `PA2` (`USART2_TX`) | `GPIO16` (`RX2`) | — | 115200 Bd, 8N1 |
| UART Node TX → Host RX | `PA3` (`USART2_RX`) | `GPIO17` (`TX2`) | — | 115200 Bd, 8N1 |
| OLED I2C Clock | `PA8` (`I2C3_SCL`) | — | `SCL` | 400 kHz Fast Mode |
| OLED I2C Data | `PC9` (`I2C3_SDA`) | — | `SDA` | 400 kHz Fast Mode |
| OLED Power | — | `3V3` | `VCC` | Regulated 3.3 V rail |
| Shared Ground | `GND` | `GND` | `GND` | Common reference (required) |
| Bench ADC Bypass | `PA1` → `GND` | — | — | Required when 10k/10k battery divider is not attached |
| Operator Controls | `PA0` (User Button) | `GPIO0` (`BOOT`) | — | `BOOT`: select target · `PA0`: page / 2 s arm |

---

## How the Audit Works (Protocol & State Flow)

```mermaid
sequenceDiagram
    participant Target as BLE Peripheral (LAB-UNSAFE / LAB-SAFE)
    participant ESP as ESP32-WROOM-32D (NimBLE)
    participant STM as STM32F407VG (HAL + SPSC Ring)
    participant OLED as SSD1306 OLED

    Note over ESP,STM: Mode 1 — PASSIVE_AUDIT (Boot Default, Orange LED PD13)
    Target-->>ESP: Legacy BLE ADV_IND (no SCAN_REQ sent)
    ESP->>ESP: SHA-256(RAM_salt || MAC) + update 4-slot table (15 s TTL)
    ESP->>STM: $TEL,AUDIT,seen,conn,uuids,rssi*CRC
    ESP->>STM: $TEL,DEV,idx,count,sel,rssi,conn,label*CRC
    STM->>OLED: Render NEARBY 4-row table + DRP:0 CRC:0

    Note over ESP,STM: Operator Highlights Target (ESP32 BOOT) & Holds STM32 PA0 for 2 s
    STM->>ESP: $CMD,MODE,2*CRC
    Note over ESP,STM: Mode 2 — GATT_SECURITY_CHECK (Red LED PD14)
    ESP->>Target: BLE Connect (unauthenticated Central, deleteBond first)
    ESP->>Target: Discover Services (16-bit first, skip OS metadata)
    ESP->>Target: ATT Read Request (0x2A19 Battery, 0xFFF1 Smart Lock)
    alt LAB-UNSAFE (flags=['read'])
        Target-->>ESP: 0x4D (77%) / "LOCK_STATUS:CLOSED" (Cleartext!)
        ESP->>STM: $TEL,GATT,WARN_CLEARTEXT,handle,00,T1:Battery:77%*CRC
        STM->>OLED: GRADE F - EXPOSED! / Open: Battery:77%
    else LAB-SAFE (flags=['encrypt-authenticated-read'])
        Target-->>ESP: ATT_ERR_INSUFFICIENT_AUTHEN (0 bytes leaked)
        ESP->>STM: $TEL,GATT,PASS_COMPLIANT,handle,00,T1:PASS_1_PROTECTED*CRC
        STM->>OLED: GRADE A - SAFE / Unauth read blocked
    end
```

### UART2 Wire Protocol (`115200 8N1`, CRC-8/SMBUS `poly=0x07`)

Every line starts with `$`, ends with `*<HEX_CRC8>\n`, and is parsed through a 4 KiB interrupt-driven SPSC ring buffer on the STM32 (`DRP` and `CRC` counters are displayed live on the OLED):

| Direction | Frame Format | Purpose |
|---|---|---|
| STM32 → ESP32 | `$CMD,MODE,<0\|1\|2>*XX` | Switch mode (`0=IDLE`, `1=PASSIVE_AUDIT`, `2=GATT_SEC_CHECK`) |
| ESP32 → STM32 | `$TEL,AUDIT,<seen>,<conn>,<uuids>,<rssi_avg>*XX` | 1 Hz anonymized room exposure summary |
| ESP32 → STM32 | `$TEL,DEV,<idx>,<count>,<sel>,<rssi>,<conn>,<label>*XX` | Stable 4-slot nearby BLE browser table (`OPN`/`BCN`) |
| ESP32 → STM32 | `$TEL,GATT,<verdict>,<handle_hex>,<sec_hex>,<detail>*XX` | Consolidated worst-case Mode 2 security verdict |
| ESP32 → STM32 | `$TEL,STAT,<mode>,<uptime_s>*XX` | 2 Hz radio heartbeat and uptime |

### Simulated Lab Postures (`tools/ble_lab_peripheral.py`)

| Mode | Advertised Name | BlueZ GATT Flags | OLED Verdict | Browser Dashboard (`127.0.0.1:8765`) |
|---|---|---|---|---|
| `--mode unsafe` | `LAB-UNSAFE` | `read` (`0x2A19` Battery, `0xFFF1` Lock) | `GRADE F - EXPOSED!` (`Open: Battery:77%`) | Red breach alert + live leaked telemetry log |
| `--mode weak` | `LAB-WEAK` | `encrypt-read` (`0xFFF1` Just Works) | `GRADE C - WEAK ENC` (`Just Works (no MITM)`) | Amber weak-pairing warning |
| `--mode safe` | `LAB-SAFE` | `encrypt-authenticated-read` (`0xFFF1`) | `GRADE A - SAFE` (`Unauth read blocked`) | Green protected banner (`0` unauthorized reads) |

---

## Real Hardware Bugs Diagnosed & Solved

Every bug below surfaced on physical hardware during bring-up and live testing, and was resolved in firmware before final verification:

| Component | Symptom Observed on Hardware | Root Cause | Fix Implemented |
|---|---|---|---|
| **STM32 Clock / UART** | Garbled UART (~36.9 kBd) and 3.1x slow SysTick (`2 s` hold took `6 s`) | HAL defaulted to 25 MHz HSE despite 8 MHz crystal on DISC1 | Added `-DHSE_VALUE=8000000U` in [`stm32_host/platformio.ini`](stm32_host/platformio.ini) (`USART2->BRR = 0x16C`, 115,385 Bd) |
| **ESP32 NimBLE 1.4.3** | Every connectable target timed out (`rc=13`) and appeared inverted (`BCN` vs `OPN`) | Upstream `NimBLEAdvertisedDevice::isConnectable()` applies Extended-Adv bitmasks to legacy HCI event types (`ADV_IND=0`, `NONCONN_IND=3`) | Replaced with `adv_is_connectable_fixed()` inspecting `adv->getAdvType()` directly in [`ble_auditor.cpp`](esp32_ble_node/src/ble_auditor.cpp) |
| **ESP32 ↔ BlueZ GATT** | `LAB-UNSAFE` falsely reported `GRADE A - SAFE` | BlueZ's built-in encrypted BLE MIDI service (`03b80e5a-...`, handle `0x0015`) triggered NimBLE auto-`secureConnection()`, timing out (`rc=13`) and dropping the link (`rc=7 / ENOTCONN`) before `0x180F`/`0xFFF0` were reached | Sorted 16-bit services first, filtered OS metadata (`0x1800/0x1801/0x180A/MIDI`), added bounded reconnect (`kGattMaxReconnects=3`), cleared stale bonds (`deleteBond`), and separated `ERR_DISCONNECT` from `PASS_COMPLIANT` |
| **ESP32 Scan Memory** | Unbounded heap growth & raw MAC retention during continuous Mode 1 scan | `NimBLEScan::m_maxResults` defaults to `0xFF`, retaining every seen advertiser in RAM | Set `scan->setMaxResults(0)` so NimBLE frees each record immediately after `onResult()` |
| **STM32 USART2 ISR** | Permanent silent UART RX lockup under concurrent `TX`/`RX` | `HAL_UART_Receive_IT()` inside ISR returned `HAL_BUSY` while `HAL_UART_Transmit()` held `huart->Lock` | Added `ensure_uart_rx_armed()` recovery flag + `RxState` check in [`app_main.c`](stm32_host/Core/Src/app_main.c) |
| **STM32 `PA1` ADC** | Immediate `WARN: LOW BATTERY!` IDLE lockout during USB-only bench testing | Unconnected `PA1` floated to ~2.1 V (above the 1.5 V bench bypass threshold) | Jumpered `PA1 -> GND` on bench and added immediate Mode 2 disarm on sudden `< 3.2 V` voltage dips |

---

## Repository Structure

```text
.
├── HARDWARE_WIRING_AND_BRINGUP.md       Pin tables, wiring guide, and power safety checklist
├── stm32_host/                          STM32F407VG Discovery host firmware (C11, PlatformIO + STM32Cube HAL)
│   ├── platformio.ini                   Board disco_f407vg, -DHSE_VALUE=8000000U, -Wall -Wextra
│   ├── CUBEMX_CONFIG.md                 Peripheral & clock configuration reference
│   ├── Core/Inc/                        protocol.h, uart_ringbuf.h, ssd1306_i2c3.h, ui_dashboard.h, sd_logger.h, app_main.h
│   ├── Core/Src/                        HAL init, CRC-8 parser, 4 KiB SPSC ring, SSD1306 driver, OLED UI, state machine
│   └── tests/                           Host ASan/UBSan unit & integration tests (17/17 groups) + HAL mocks
├── esp32_ble_node/                      ESP32-WROOM-32D BLE front-end firmware (C++, PlatformIO + NimBLE 1.4.3)
│   ├── platformio.ini                   Pinned espressif32@^6.10.0 (core 2.x), NimBLE-Arduino@^1.4.2
│   ├── include/                         lab_config.h, app_types.h, uart_protocol.h, allowlist_nvs.h, ble_auditor.h, usb_console.h
│   └── src/                             Mode 1 SHA-256 passive audit, Mode 2 GATT probe, BOOT cursor, NVS allowlist, USB CLI
└── tools/
    └── ble_lab_peripheral.py            Linux BlueZ D-Bus simulated IoT target (unsafe/weak/safe) + live HTTP dashboard
```

---

## Quick Start

### Prerequisites

- **Host tests:** `gcc` with AddressSanitizer & UndefinedBehaviorSanitizer
- **Firmware builds/flashing:** [PlatformIO Core](https://platformio.org/) (`pio`)
- **Simulated IoT target (Linux):** Python 3, BlueZ (`bluetoothd`), `python3-dbus`, `python3-gi`

### 1. Run the Host Unit & Integration Tests (No Hardware Required)

Runs all 17 test groups (CRC-8 framing, `$TEL,DEV` / `$TEL,GATT` parsing, ring-buffer wrap, `PA0` debounce/long-press, `PA1` battery hysteresis, UART `HAL_BUSY` recovery, OLED layout, and SD CSV formatting) under ASan + UBSan:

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

### 2. Build & Flash the STM32F407VG Discovery Host

Verified footprint: **Flash 1.9% (20,200 B) / RAM 4.9% (6,368 B)**, 0 compiler warnings.

```sh
pio run -d stm32_host -e disco_f407vg            # build
pio run -d stm32_host -e disco_f407vg -t upload  # flash via on-board ST-LINK/V2.1
```

### 3. Build & Flash the ESP32-WROOM-32D BLE Node

Verified footprint: **Flash 47.8% (625,897 B) / RAM 11.5% (37,716 B)**, 0 compiler warnings.

```sh
pio run -d esp32_ble_node -e esp32dev            # build
pio run -d esp32_ble_node -e esp32dev -t upload  # flash over USB-UART (e.g. /dev/ttyUSB0)
```

### 4. Run the Controlled BLE IoT Target & Live Dashboard

Start the simulated Smart Lock & Battery Sensor on a Linux host with BlueZ, then open **`http://127.0.0.1:8765`**:

```sh
python3 -u tools/ble_lab_peripheral.py --mode unsafe   # Open GATT -> OLED GRADE F + Red Breach Alert
python3 -u tools/ble_lab_peripheral.py --mode weak     # Just Works -> OLED GRADE C + Amber Alert
python3 -u tools/ble_lab_peripheral.py --mode safe     # LESC + MITM -> OLED GRADE A + Green Protected
```

On the hardware kit: press **ESP32 `BOOT`** to highlight `LAB-UNSAFE` (or `LAB-SAFE`) on the OLED, then hold **STM32 `PA0`** for 2 seconds to trigger Mode 2 (`SEC-CHK`). Short-press `PA0` to return to `NEARBY` or toggle `SUMMARY`.
