# Hardware Wiring and Bring-Up Guide

**Project:** CMPE 453 Embedded Systems Term Project (BLE Security Awareness and Defensive Compliance Audit Kit)
**Hardware:** STM32F407G-DISC1 + ESP32 (ESP-32S 30-pin) + 0.96" SSD1306 OLED + SPI micro-SD Module + 18650 / TP4056 / MT3608 Power Chain

## 1. Safety Checklist Before Power-On

Complete every check below before applying USB or battery power:

1. **Unplug all power before rewiring:** Disconnect both USB cables (ST-LINK mini-USB and ESP32 USB) and disconnect the 18650 battery before touching any jumper wire.
2. **Trim MT3608 to 5.00 V under NO LOAD first:** Use a **DW01A-protected TP4056** module (includes onboard DW01A + FS8205A over-discharge/short-circuit protection). Connect the 18650 cell to TP4056 `B+`/`B-`, wire TP4056 `OUT+` through an SPST main power switch to MT3608 `VIN+` (and `OUT-` to `VIN-`), and leave MT3608 `VOUT+`/`VOUT-` completely disconnected from the STM32, ESP32, and SD module. Place a **100--470 uF (>= 10 V) bulk decoupling capacitor** across the 5 V rail (`VOUT+`/`VOUT-`) to absorb BLE TX and SD write current transients. Measure `VOUT+` to `VOUT-` with a multimeter and turn the potentiometer until it reads **5.00 V** (stay strictly within 4.95 V to 5.05 V; MT3608 modules ship set to arbitrary voltages up to 24 V that will instantly destroy 5 V inputs).
3. **Never connect USB while battery 5 V rail is live:** Do not plug in ST-LINK USB or ESP32 USB while the MT3608 5 V rail is connected to the boards, as back-feeding across the shared 5 V rail can damage the laptop USB port or Discovery board regulator. Use a physical SPST power switch on the MT3608 output (or Schottky OR-ing diodes) and switch battery power OFF before connecting any USB cable.
4. **Verify micro-SD module voltage and MISO level:**
   - Standard micro-SD breakout boards with an onboard 3.3 V LDO (AMS1117-3.3) and 74LVC125 level shifter must be powered from the **5 V** rail (`VCC -> 5V`).
   - Bare 3.3 V micro-SD breakouts (no onboard LDO) must be powered strictly from **3.3 V** (`ESP32 3V3`), never 5 V.
   - STM32 `PB14` (`SPI2_MISO`) is 5 V-tolerant (`FT`), so either 3.3 V or 5 V MISO is electrically safe for the STM32.
5. **Power SSD1306 OLED from ESP32 `3V3` and wire to `I2C3` (`PA8/PC9`):**
   - Do **not** wire the OLED to `I2C1` (`PB6/PB9`), because those pins are permanently connected to the onboard CS43L22 audio DAC on the STM32F407G-DISC1.
   - Power the OLED `VCC` from the **ESP32 `3V3` pin** (1 A AMS1117 regulator) rather than the Discovery board's `3V` pin (150 mA LD3985 regulator). This keeps the OLED pull-ups at 3.3 V (safe on FT pins `PA8/PC9`) and protects the Discovery board regulator from overload.
6. **18650 Li-ion handling:** Charge the cell only via TP4056 with the kit switched OFF (so C/10 charge termination works accurately), verify cell polarity before inserting into the holder, and never charge unattended.

## 2. Master Pin Budget and Pin-by-Pin Wiring Tables

### 2.1 STM32F407G-DISC1 to ESP32 ESP-32S (30-pin) UART Link

Logic is 3.3 V direct (no level shifter required). On the Discovery board, `VDD` is approximately 3.0 V through the BAT60J Schottky diode (`VOH >= 2.6 V`), which satisfies the ESP32 CMOS input threshold (`VIH >= 2.475 V`). `PA3` is 5 V-tolerant (`FT`), so 3.3 V from ESP32 `GPIO17` is safe.

| Signal | STM32F407G-DISC1 Pin | Alternate Function | ESP32 (ESP-32S) Pin | Notes |
| :- | :- | :- | :- | :- |
| STM32 TX -> ESP32 RX | `PA2` | `USART2_TX` (AF7) | `GPIO16` (`RX2`) | Mode commands (`$CMD,MODE,...`) |
| ESP32 TX -> STM32 RX | `PA3` | `USART2_RX` (AF7) | `GPIO17` (`TX2`) | Telemetry (`$TEL,AUDIT/GATT/STAT`) |
| Common Ground | Any `GND` header pin | Ground | `GND` | Mandatory shared reference |

Default baud rate: **115200 Bd, 8N1** (matches `CUBEMX_CONFIG.md` and `lab_config.h`). Both sides can be raised to **460800 Bd** for the high-rate UART stress benchmark (test T4).

### 2.2 STM32F407G-DISC1 to 0.96" SSD1306 OLED (I2C3, Address `0x3C`)

| Signal | STM32F407G-DISC1 Pin | Alternate Function | OLED Pin | Power / Notes |
| :- | :- | :- | :- | :- |
| I2C Clock | `PA8` | `I2C3_SCL` (AF4, Open-Drain) | `SCL` | 400 kHz Fast Mode; avoids `I2C1` DAC conflict |
| I2C Data | `PC9` | `I2C3_SDA` (AF4, Open-Drain) | `SDA` | 400 kHz Fast Mode |
| Power (3.3 V) | Do not use DISC1 `3V` | None | `VCC` | Wire to **ESP32 `3V3` pin** (1 A AMS1117) |
| Ground | Any `GND` header pin | Ground | `GND` | Shared ground bus |

### 2.3 STM32F407G-DISC1 to micro-SD Module (SPI2, 10.5 MHz)

| Signal | STM32F407G-DISC1 Pin | Alternate Function | micro-SD Pin | Notes |
| :- | :- | :- | :- | :- |
| SPI Clock | `PB13` | `SPI2_SCK` (AF5) | `SCK` / `CLK` | Prescaler `/4` from 42 MHz APB1 = 10.5 MHz |
| SPI MISO | `PB14` | `SPI2_MISO` (AF5) | `MISO` / `DO` | `PB14` is 5 V-tolerant (`FT`) |
| SPI MOSI | `PB15` | `SPI2_MOSI` (AF5) | `MOSI` / `DI` | Data to SD card |
| Chip Select | `PB12` | `GPIO_Output` | `CS` | Idle HIGH, active LOW |
| Power | None | Supply rail | `VCC` | `5V` rail if module has 3.3 V LDO; `3.3V` if bare |
| Ground | Any `GND` header pin | Ground | `GND` | Shared ground bus |

### 2.4 Battery, Power Chain, and ADC Sense

| Stage / Signal | Source Connection | Destination Connection | Notes |
| :- | :- | :- | :- |
| Li-ion Cell | 18650 Positive (`+`) | DW01A-protected TP4056 `B+` | 3.7 V nominal, 2450 mAh cell |
| Li-ion Cell | 18650 Negative (`-`) | DW01A-protected TP4056 `B-` | Double-check polarity |
| Boost Input | TP4056 `OUT+` -> SPST switch -> Switched `VBAT` | MT3608 `VIN+` (`OUT-` -> `VIN-`) | SPST switch isolates both boost and ADC divider |
| 5.0 V Rail | MT3608 `VOUT+` (trimmed 5.00 V no-load) + `100--470 uF` bulk cap to `GND` | DISC1 `5V` pin + ESP32 `VIN` + SD `VCC` (if 5 V module) | Never connect while USB is plugged in |
| Ground Bus | MT3608 `VOUT-` | DISC1 `GND` + ESP32 `GND` + OLED `GND` + SD `GND` | Single star ground |
| Battery Sense Top | Switched `OUT+` (downstream of SPST switch) | `10 kOhm` resistor #1 -> Divider Midpoint | Draws ~210 uA ON, **0 uA OFF** (prevents off-state drain) |
| Battery Sense Bottom | Divider Midpoint | `10 kOhm` resistor #2 -> `GND` | Half-voltage scaling (`V_PA1 = VBAT / 2`) |
| ADC Input | Divider Midpoint (+ optional `100 nF` cap to `GND`) | STM32 `PA1` (`ADC1_IN1`) | `3.4 V` disarms Mode 2; `3.2 V` (3 consec. samples) enters IDLE & closes SD; jumper `PA1 -> GND` on USB bench |

### 2.5 STM32F407G-DISC1 Onboard UI (No External Wiring Needed)

| Pin | Board Function | Behavior in Firmware |
| :- | :- | :- |
| `PA0` | Blue User Button (active HIGH) | Short press (< 2 s): toggle `NEARBY` / `SUMMARY` OLED pages in Mode 1, or return to `PASSIVE_AUDIT` from Mode 2 / `IDLE`. Long press (>= 2 s): arm or disarm `GATT_SECURITY_CHECK`. |
| `PD12` | Green LED | ON in `IDLE` mode |
| `PD13` | Orange LED | ON in `PASSIVE_AUDIT` mode (default at boot) |
| `PD14` | Red LED | ON when `GATT_SECURITY_CHECK` is armed |
| `PD15` | Blue LED | 80 ms pulse on valid UART/SD activity; 4 Hz blink on low-battery warning |

## 3. ASCII Wiring Diagram

```text
                       POWER CHAIN (USB UNPLUGGED WHEN LIVE)
  +------------+     +---------------+   [SW]       +------------------+
  | 18650 Cell |---->| TP4056+DW01A  |---/ ---+---->| MT3608 Boost     |===> 5.00V Rail (+ 100-470uF cap to GND)
  | 3.7V 2450  | B+  | Charger/Prot  | OUT+   |     | (TRIM 5.00V NO   |     |   |   |
  +------------+     +---------------+        |     |  LOAD FIRST!)    |     |   |   |
                                              |     +------------------+     |   |   |
     (Downstream of SPST: 0 uA off-state)     |                              |   |   |
        +---[10k]----+---[10k]---- GND <------+                              |   |   |
                     |                                                       |   |   |
                     +===> STM32 PA1 (ADC1_IN1) (+ 100nF to GND)             |   |   |
                                                                   |   |   |
    +-------------------------------+          +-------------------+   |   |
    |      ESP32 (ESP-32S)          |          |                       v   |
    |  VIN <========================+==========+      +--------------------+
    |  GND <------------------------+----------+------| STM32F407G-DISC1   |
    |                               |          |      |  5V  <-------------+
    |  GPIO17 (TX2) --------------->+----------+----->|  PA3 (USART2_RX)   |
    |  GPIO16 (RX2) <---------------+----------+------|  PA2 (USART2_TX)   |
    |                               |                 |                    |
    |  3V3 =================+       |                 |  PA8 (I2C3_SCL) ---+---> OLED SCL
    +-----------------------|-------+                 |  PC9 (I2C3_SDA) ---+---> OLED SDA
                            |                         |                    |
                            +========================>| OLED VCC (3.3V)    |
                                       GND ---------->| OLED GND           |
                                                      |                    |
                            +-------------------------|  PB13 (SPI2_SCK)   |---> SD SCK
                            |   5V (if LDO) or 3V3 -->|  PB14 (SPI2_MISO)  |<--- SD MISO
                            |          GND ---------->|  PB15 (SPI2_MOSI)  |---> SD MOSI
                            |   (micro-SD Module)     |  PB12 (GPIO CS)    |---> SD CS
                            +-------------------------|                    |
                                                      |  PA0  : User Btn   |
                                                      |  PD12 : Green IDLE |
                                                      |  PD13 : Org AUDIT  |
                                                      |  PD14 : Red SECCHK |
                                                      |  PD15 : Blue ACT   |
                                                      +--------------------+
```

## 4. Step-by-Step Home Bring-Up and Owned-Peripheral Compliance Test

Work through each stage in order. Keep the battery disconnected during Stages 1 through 5.

### Stage 1: USB-Only STM32 Host Bring-Up

1. `stm32_host/` is a ready PlatformIO project (`platformio.ini`, board `disco_f407vg`, STM32Cube HAL). `Core/Src/main.c`, `stm32f4xx_hal_msp.c` and `stm32f4xx_it.c` already hold the clock and peripheral setup from `CUBEMX_CONFIG.md`; no CubeMX step is needed. `USE_FATFS` stays off for Stages 1 to 3.
2. Connect only the Discovery board's **mini-USB (CN1, ST-LINK)** to your PC, and jumper **`PA1 -> GND`** during USB-only bench testing (Stages 1--5) so floating ADC noise cannot cross the 1.5 V battery-present threshold and trigger low-battery lockout.
3. Build and flash from `stm32_host/`:
   ```sh
   pio run
   pio run -t upload
   ```
4. **Verify:** Orange LED (`PD13`) lights at boot (`PASSIVE_AUDIT`). Short-press `PA0` to toggle the `NEARBY` and `SUMMARY` OLED views. Hold `PA0` for 2 seconds to arm Red (`PD14`, `GATT_SECURITY_CHECK`), then short-press `PA0` to return to Orange (`PD13`).

### Stage 2: USB-Only ESP32 Defensive Auditor Bring-Up

1. Connect only the **ESP32 USB cable** to your PC (keep UART wires disconnected from STM32).
2. From `esp32_ble_node/`, build, flash, and monitor:
   ```sh
   pio run -t upload
   pio device monitor -b 115200
   ```
3. **Verify:** The serial monitor prints `[TX->STM32] $TEL,AUDIT,<total>,<conn>,<uuids>,<rssi>*XX` once per second and `$TEL,STAT,1,<uptime>*XX` every 2 seconds. Confirm that zero raw MAC addresses appear anywhere in the output.

### Stage 3: Connect 3-Wire UART and SSD1306 OLED (USB Powered)

1. Unplug both USB cables.
2. Wire UART2 (`PA2 -> GPIO16`, `PA3 <- GPIO17`, `GND <-> GND`).
3. Wire OLED (`PA8 -> SCL`, `PC9 -> SDA`, `ESP32 3V3 -> VCC`, `GND -> GND`).
4. Plug both USB cables into the same PC (sharing USB ground) so STM32 and ESP32 power up together (no battery connected).
5. **Verify:**
   - STM32 Blue LED (`PD15`) pulses every second as valid CRC-8 frames arrive.
   - OLED shows `AUDIT`, live `GRADE:<A-F>(<score>) BLE:<n>`, `Conn Open`, `Svc UUIDs`, `Avg RSSI`, `DRP:0 CRC:0`, and `SD:NO UP:<seconds>`.
   - Press `PA0` briefly to switch to `IDLE` and confirm the OLED header updates to `IDLE` and ESP32 pauses audit telemetry.

### Stage 4: Wire micro-SD Module and Enable FatFs Logging

1. Unplug both USB cables.
2. Format a micro-SD card (up to 32 GB) as **FAT32** on your PC and insert it into the micro-SD module.
3. Wire `SPI2` (`PB13 SCK`, `PB14 MISO`, `PB15 MOSI`, `PB12 CS`, `GND`, and `VCC` matched to your module's LDO).
4. Add FatFs and an SPI SD-card driver (`ff.h`, `diskio` on `SPI2` with `SD_CS` on `PB12`) to the PlatformIO project, add `-DUSE_FATFS` to `build_flags` in `stm32_host/platformio.ini`, rebuild, and reflash STM32. (Not in the project yet.)
5. **Verify:** OLED bottom-left changes from `SD:NO` to `SD:OK`. After 30 seconds, switch to `IDLE`, power down, move the SD card to your PC, and confirm `ble_audit.csv` contains anonymized `AUDIT` rows with timestamp and battery voltage columns.

### Stage 5: Defensive GATT Security Compliance Test (Your Own Test Peripheral)

This test validates Mode 2 (`GATT_SECURITY_CHECK`) purely defensively against a dummy BLE GATT server that you own (for example, a smartphone running **nRF Connect for Mobile**):

1. **Create your dummy test peripheral (Phone 1):**
   - Open **nRF Connect** -> **Configure GATT Server** -> Add a custom service (for example UUID `0xFF10`) with one readable custom characteristic (`0xFF11`) containing synthetic dummy text (for example `"TEST_STATUS_OK"`).
   - Enable **Advertiser** in nRF Connect so Phone 1 advertises your custom service.
   - Note Phone 1's active BLE MAC address (displayed in nRF Connect or a second scanner).
2. **Add your test peripheral to the allowlist (no reflash needed):**
   - Keep the STM32 out of Mode 2 (red LED off).
   - Open the ESP32 USB console: `pio device monitor -b 115200` in `esp32_ble_node/`.
   - Type `pick`. After 5 s a numbered list of nearby advertisers appears (MAC, RSSI, connectable, name), sorted by signal; Phone 1 is usually near the top.
   - Type `allow <#>` for Phone 1 (or `allow aa:bb:cc:dd:ee:ff`). `list` shows the allowlist, `remove <#>` deletes an entry. The list is kept in ESP32 flash and survives reboots; up to 8 entries.
   - Add only devices you own or have the owner's permission to test.
3. **Test A (Unauthenticated / Cleartext Baseline):**
   - On Phone 1's custom characteristic `0xFF11`, leave permissions as plain `READ` (no encryption, no MITM flag).
   - Hold STM32 `PA0` for **2 seconds** until the Red LED (`PD14`) lights and the OLED shows `SEC-CHK`.
   - **Expected result:** The ESP32 connects directly as a standard BLE Central, detects that `0xFF11` permits unauthenticated reads, and streams `$TEL,GATT,WARN_CLEARTEXT,<handle>,00,T1:OPEN_UNAUTH_READ*XX` (`T1` = allowlist entry 1). The STM32 OLED shows `RES: WARN_CLEARTEXT` and logs the compliance warning to `ble_audit.csv`.
4. **Test B (Hardened LE Secure Connections + MITM Defense):**
   - Short-press `PA0` on STM32 to disarm Mode 2.
   - On Phone 1, change characteristic `0xFF11` permission to **Read Encrypted MITM** (requiring LE Secure Connections authenticated pairing).
   - Hold STM32 `PA0` for **2 seconds** to rerun Mode 2.
   - **Expected result:** Phone 1 rejects the unauthenticated GATT read (`ATT Insufficient Authentication/Encryption`). The ESP32 emits `$TEL,GATT,PASS_AUTH_REQ,<handle>,00,T1:UNAUTH_REJECTED*XX` followed by `PASS_COMPLIANT`. The STM32 OLED displays `RES: PASS_COMPLIANT` and logs the passing compliance result to `ble_audit.csv`.
   - **Cleanup:** After the lab session, `remove` the entries you no longer test.

### Stage 6: Switch to 18650 Battery Power

1. **Unplug BOTH USB cables** (ST-LINK USB and ESP32 USB) from the laptop.
2. With the MT3608 disconnected from the boards, verify `VOUT = 5.00 V` on your multimeter under no load.
3. Switch OFF the main power switch, connect the `5V` rail, `GND`, and the `10k / 10k` battery divider to `PA1`.
4. Switch ON battery power.
5. **Verify:**
   - Both boards boot into `PASSIVE_AUDIT` (Orange LED `PD13`).
   - OLED top-right displays realistic battery voltage (for example `BAT:4.10V` on a freshly charged 18650).
   - Measure the `5V` rail under active scanning to confirm it stays within `4.75 V` to `5.25 V`.
   - If the cell drops below `3.40 V`, Mode 2 automatically disarms and the Blue LED blinks at 4 Hz (`WARN: LOW BATTERY!`, 50 mV hysteresis); after 3 consecutive 1 s readings below `3.20 V`, the STM32 commands `IDLE`, cleanly closes `ble_audit.csv`, and keeps the low-battery OLED warning latched.
