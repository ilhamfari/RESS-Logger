# Phase 1 notes: board support (done, not yet tested on hardware)

Branch `hw-v2`. The STM32 firmware builds (134.5 KB flash = 12.8 %, 50.8 KB RAM = 38.8 %). The ESP32 changes could not be built here (PlatformIO is not installed).

## What changed

**STM32 pin map** (matches `REES Control Only 2.pdf`)

| Function | Pins | Where |
|---|---|---|
| Shared SPI bus (SD, W25Q128, W5500) | PB3/PB4/PB5 = SPI3 | `spi.c`, `spi_bus.c`; SPI1 and SPI2 removed |
| Chip selects, idle HIGH from reset | SD PA4, flash PA15, W5500 PB12 | `gpio.c` |
| W5500 | RST PC5, INT PC4 | `main.h`, `w5500_port.c` |
| Relays (2, active HIGH) | PA7 (OUT_0), PC0 (OUT_1) | `relay.c`, `ress_config.h` |
| Digital inputs | PA5, PA6 (inputs only for now, no logic yet) | `gpio.c` |
| ADS1115 ALERT | PA1 (input only for now) | `gpio.c` |
| ESP32 link | USART2 PA2/PA3, EN reset PC3 (driven HIGH) | `esp_bridge.c`, `stm32f4xx_it.c` |
| RS485 channels | USART1 PA9/PA10, USART3 PD8/PD9, USART6 PC6/PC7 (new) | `usart.c` |
| I2C1 | PB6/PB7 (unchanged) | |

**New modules**
- `spi_bus.c/.h`: one clock setting per slave, applied right before each chip select goes low; reports error E1201 if two chip selects overlap. The SD, flash and W5500 drivers call it.
- `health.c/.h`: error registry with codes `E<CC><RR>`, boot probes for RTC, EEPROM, ADS1115, flash, SD and W5500. Console commands `ERR` (or `HEALTH`) and `ERR CLEAR`.

**Other**
- Relays: 2 instead of 4 everywhere (STM32, ESP32 web page, MQTT `deviceId`, `MQTT_RELAY_CONTROL.md`). The `DATA,RELAY` frame still carries 4 values; the last two are always 0.
- Relay state is now stored at flash address `0x0FF000`, the last sector of the 1 MB reserved area (the old `0x1FF000` would be inside the log ring).
- Flash driver (`w25q16.*`, name kept) now expects the W25Q128 id `EF 40 18` and 16 MB.
- `RESS LOGGER.ioc` updated by hand to the same pin map (SPI1/SPI2 removed, USART6 added, new labels and initial levels).

## Things to know before testing

1. **Modbus is still one channel** (the existing single-bus driver, on USART1). On the new board USART1 is the **RS485-2 connector**. Channels 1 and 3 are initialised but not used until phase 2.
2. **DE/RE pins (PD0, PD1, PE10) are not driven.** Your RS485 modules look auto-direction. If they are not, say so and I add DE/RE control.
3. **EEPROM address**: the code still expects 0x57 (all three address jumpers to 3V3). If you set the jumpers differently, boot probe reports E0201 and says which address answered.
4. **I2C**: if the board has no I2C pull-ups the boot probe will show E0101 (RTC), E0201 (EEPROM) and E0501 (ADS1115) together. That pattern means the pull-ups, not three broken chips.
5. **CubeMX**: `ProjectManager.KeepUserCode=false` is set in the `.ioc`. Do not press Generate Code without committing first; the hand-edited `Core/` files hold user code CubeMX may overwrite.
6. Not done yet: ESP link health (E10xx), DI logic, ADS1115 reading, USB and console unchanged.
7. Nothing was flashed or run on hardware. The ESP32 code (`mqtt_client.cpp`, `web_server.cpp`) was edited but not compiled.

## Suggested first hardware test

1. Flash the STM32, open the USB console, type `ERR`. Expect a list of components, each OK or with a code.
2. `CHECK` for the full report, `RELAY 1 1` and `RELAY 2 1` to see the relays.
3. Read the `ERR` pattern against item 4 above.
