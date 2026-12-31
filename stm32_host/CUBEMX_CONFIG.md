# STM32CubeMX Configuration Guide (STM32F407G-DISC1)

> **Now reference only (2026-12-17).** `stm32_host/` is a PlatformIO project and `Core/Src/main.c`, `stm32f4xx_hal_msp.c` and `stm32f4xx_it.c` implement these settings by hand, so no CubeMX step is needed. Keep this file in sync if a pin or clock changes.

This guide gives the exact STM32CubeMX settings needed to generate a CMake project that drops straight onto the `Core/Inc` and `Core/Src` modules in this folder.

## 1. Board & Clock Setup

1. Open **STM32CubeMX** -> **New Project** -> **Board Selector** -> search `STM32F407G-DISC1`.
2. Answer **Yes** to "Initialize all peripherals with their default Mode" (preconfigures 8 MHz HSE crystal, `PA0` User Button, and `PD12` to `PD15` Discovery LEDs).
3. In **Clock Configuration**:
   - Input frequency: `8 MHz` (HSE Crystal/Ceramic Resonator).
   - PLL Source Mux: `HSE`.
   - `PLLM = /8`, `PLLN = x336`, `PLLP = /2` -> `SYSCLK = 168 MHz`.
   - `APB1 Prescaler = /4` (`42 MHz` peripheral clock, `84 MHz` timer clock).
   - `APB2 Prescaler = /2` (`84 MHz` peripheral clock).

## 2. Peripheral Configuration Table

| Peripheral | Pins | Mode & Parameters | Notes |
| :- | :- | :- | :- |
| `USART2` | `PA2` (TX), `PA3` (RX) | Asynchronous, `115200` Bd, 8N1, NVIC **USART2 global interrupt = Enabled** | Matches `UART_LINK_BAUD` in `esp32_ble_node/include/lab_config.h`. For full-rate bench test T4, set both sides to `460800` Bd. |
| `I2C3` | `PA8` (SCL), `PC9` (SDA) | I2C Fast Mode, `400 kHz`, 7-bit addressing, pins Open-Drain | Avoids `I2C1` (`PB6/PB9`) which is wired to the onboard CS43L22 audio DAC. |
| `SPI2` | `PB13` (SCK), `PB14` (MISO), `PB15` (MOSI) | Full-Duplex Master, Hardware NSS Disabled, Prescaler `4` (`10.5 MHz`), CPOL Low, CPHA 1 Edge, 8-bit | Used by the micro-SD card module. |
| `GPIO_Output` | `PB12` | Output level **High**, Push-Pull, No pull, label `SD_CS` | Manual SPI chip select for micro-SD card (idle HIGH). |
| `ADC1` | `PA1` (`ADC1_IN1`) | Single-ended, 12-bit resolution, Right alignment, Sampling Time `84 Cycles` | Reads midpoint of `10k / 10k` 18650 battery divider (downstream of SPST switch); jumper `PA1 -> GND` on USB bench. |
| `GPIO_Input` | `PA0` | Input (board default, external pull-down on DISC1) | Short press toggles `NEARBY`/`SUMMARY` in Mode 1 or returns to Mode 1 from Mode 2/IDLE; 2 s hold arms/disarms Mode 2. |
| `GPIO_Output` | `PD12`, `PD13`, `PD14`, `PD15` | Output Push-Pull (board defaults) | Green=IDLE, Orange=AUDIT, Red=SEC-CHK armed, Blue=UART/SD activity or low-batt blink. |
| `FATFS` (Stage 4) | Middleware -> `FATFS` | User-defined (SPI SD driver) | Optional for Stages 1 to 3. Leave disabled until Stage 4; add `-DUSE_FATFS` when enabled. |

> **Tip:** Disable unused onboard peripherals (`I2S3`, `I2C1` CS43L22 audio DAC, `SPI1` MEMS accelerometer, `USB_OTG_FS`) if you want minimum DISC1 current draw on battery power (keeps the 3.0 V LD3985 rail well below 150 mA).

## 3. Project Manager Settings

1. **Project** tab:
   - Project Name: `ble_audit_host`
   - Toolchain / IDE: **CMake**
2. **Code Generator** tab:
   - Check **"Generate peripheral initialization as a pair of '.c/.h' files per peripheral"**.
3. Click **Generate Code**.

## 4. Drop-In Integration (CMake + 4 Lines in `main.c`)

Copy `Core/Inc/*.h` and `Core/Src/*.c` from `stm32_host/` into your generated project's `Core/Inc/` and `Core/Src/` folders.

### Add sources in the user section of `CMakeLists.txt`

```cmake
target_sources(${CMAKE_PROJECT_NAME} PRIVATE
    Core/Src/protocol.c
    Core/Src/uart_ringbuf.c
    Core/Src/ssd1306_i2c3.c
    Core/Src/ui_dashboard.c
    Core/Src/sd_logger.c
    Core/Src/app_main.c
)

# Uncomment in Stage 4 once CubeMX FATFS middleware is enabled:
# target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE USE_FATFS)
```

### Add 4 lines inside CubeMX `Core/Src/main.c`

1. Include header inside `/* USER CODE BEGIN Includes */`:
```c
#include "app_main.h"
```

2. Initialize host app inside `/* USER CODE BEGIN 2 */` (after `MX_USART2_UART_Init()`, `MX_I2C3_Init()`, `MX_ADC1_Init()`):
```c
app_init(&huart2, &hi2c3, &hadc1);
```

3. Run super-loop inside `/* USER CODE BEGIN WHILE */`:
```c
app_loop();
```

4. Forward UART RX and error interrupt callbacks inside `/* USER CODE BEGIN 4 */`:
```c
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    app_uart_rx_cplt_isr(huart);
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    app_uart_error_isr(huart);
}
```

## 5. Build & Flash Commands

```sh
cmake --preset Debug
cmake --build --preset Debug
arm-none-eabi-size build/Debug/ble_audit_host.elf
STM32_Programmer_CLI -c port=SWD -w build/Debug/ble_audit_host.elf -v -rst
```
