# RESS Logger: handover, notes and plan

Updated 2026-12-14. Read this first in a new chat.

## 1. Project in short

A data logger on custom hardware "HW v2", with two programs that talk over UART (460800 baud, frames `$payload*XX`):

- **STM32F407VGT6** (C, HAL, no RTOS): reads Modbus RTU on 3 RS485 ports, controls recording, keeps records in flash, writes CSV to SD card, drives 2 relays, has a USB console.
- **ESP32-S3** (C++, Arduino, PlatformIO): Wi-Fi, MQTT, web page, NTP, OTA, OLED. The STM32 watches it and resets it if it stops answering.

The STM32 must keep recording when the ESP32 is down.

## 2. Current state

Branch `hw-v2`. Last commit `b311451` (templates), pushed. This file is not committed yet.

| Done | Tested on the board? |
|---|---|
| Board support and 3 RS485 ports (phases 1 and 2) | Yes. Real meter read on RS485-2 |
| Recording controlled by the STM32, one CSV row per device, flash queue, `SDCOPY ALL` | Yes |
| ESP32 watchdog and `ERR` status | Yes |
| Up to 16 devices, 256 points (64 per device), add and remove in web page | No result reported |
| Time from the RTC without ESP32, time zone setting (default GMT+7) | No result reported |
| Device template download, upload, load, delete | Yes ("work correctly") |

## 3. How I want to work (user preferences)

- Reply in **short, simple English**.
- When I say "plan first", give the plan and wait for my OK.
- **I commit myself.** Do not commit or push unless I ask.
- Do not flash the boards without asking.
- Keep the **MQTT payload format unchanged**. Never send null values; leave out invalid points.
- Keep all existing web server settings and pages.
- Keep the web page light. Watch STM32, ESP32, EEPROM and flash memory limits.
- Do not hide the Calculation fields or replace the Larkin and GoodWe templates for now.
- Web page login: skipped for now.

## 4. Rules that must not break

- RTC, stored records, the CSV `epoch` column and MQTT `ts` are **UTC**. Only CSV time and file date, console and displays use local time.
- The CSV header carries the zone (`timestamp_utc+07:00`), so one file never mixes zones.
- Without any valid time (RTC never set and no NTP), nothing is recorded.
- Flash queue sector and layout headers write the **magic value last**. This protects against power cuts.
- Limits: `CM_MAX_*` on the STM32 must match `MODBUS_*` in [modbus_config.h](../ESP32/include/modbus_config.h).
- Data type and calculation numbers are stored: add new ones at the end only.
- `RESS_ESP_BAUD` (STM32) must match `STM32_BAUD_RATE` (ESP32).
- A new config format must convert the old one, not reset the user's setup.

## 5. Where things are

| Part | Files |
|---|---|
| STM32 main logic | [ress_app.c](../Core/Src/ress_app.c), [ress_config.h](../Core/Inc/ress_config.h) |
| Modbus | [modbus_master.c](../Core/Src/modbus_master.c), [configurable_modbus.c](../Core/Src/configurable_modbus.c), [modbus_core.c](../Core/Src/modbus_core.c) |
| Records | [flash_queue.c](../Core/Src/flash_queue.c) (W25Q128), [datalogger.c](../Core/Src/datalogger.c) (SD, folder `GWLOG2`) |
| STM32 settings (EEPROM) | [settings_store.c](../Core/Src/settings_store.c): Modbus setup, interval, time zone, relay state |
| ESP32 link | [esp_bridge.c](../Core/Src/esp_bridge.c), [esp_watch.c](../Core/Src/esp_watch.c), [stm32_uart.cpp](../ESP32/src/stm32_uart.cpp) |
| Console | [at_console.c](../Core/Src/at_console.c): `HELP`, `ERR`, `CHECK`, `SETTIME` (local time), `SDCOPY ALL`, `MB`, `ESPRESET` |
| Web page | [index.html](../ESP32/web/index.html), packed into the firmware at build time |
| Web server | [web_server.cpp](../ESP32/src/web_server.cpp) |
| ESP32 storage | Modbus setup `/modbus4.bin` and templates `/tpl/` in LittleFS; other settings in NVS |
| MQTT | [mqtt_client.cpp](../ESP32/src/mqtt_client.cpp), [MQTT_RELAY_CONTROL.md](../MQTT_RELAY_CONTROL.md) |
| Plan and hardware | [HW_V2_PLAN.md](hw-v2/HW_V2_PLAN.md), [FEATURE_SPEC.md](hw-v2/FEATURE_SPEC.md) |

`CODE_MAP.md` and the phase notes in `docs/hw-v2/` are **out of date** in places. Trust the code.

## 6. Build and flash

STM32, run in `RESS LOGGER`:

```
cmake --build --preset Debug
```

Output: `build/Debug/RESS_LOGGER.elf`. The "LOAD segment with RWX permissions" linker warning is normal.

ESP32, run in `RESS LOGGER/ESP32` (PowerShell):

```
$env:PLATFORMIO_CORE_DIR='D:\.platformio'; D:\.platformio\penv\Scripts\pio.exe run
```

Output: `.pio/build/esp32-s3-devkitc-1/firmware.bin`. It can also be uploaded on the web System page.

Older firmware for going back is in `work/before_*` folders.

**PC tests** (no board needed) are in [work/pc_tests](../work/pc_tests/). All passed on 2026-12-14.

```
pip install ziglang
python work/pc_tests/run_all.py
```

| Test | Checks |
|---|---|
| `clock` | RTC without ESP32, time zone, local file names |
| `flash_queue` | Record queue, including power cuts |
| `two_chips` | Setup transfer and 256-value records between STM32 and ESP32 code |
| `web` | Web page actions, template storage and files, real buttons in Chrome |

`ziglang` is only the C compiler for these tests and is not installed yet. The tests also need Node 22+, Chrome, and one ESP32 build (for ArduinoJson).

## 7. Plan

5 phases left.

| Phase | What | Needed from me |
|---|---|---|
| 3 | Digital and analog inputs | OK to start, 2 decisions below |
| 4 | TFT display and error information on ESP32 | Display model |
| 5 | 4G/LTE (EC200) with switching to/from Wi-Fi | SIM card, APN |
| 6 | LoRa and CAN | What each one talks to |
| 7 | Ethernet and Modbus TCP (MQTT also on STM32), full tests, OTA test | Test network |

### Phase 3 (next, not started)

Now: DI pins (PA5, PA6, LOW = active) and ADS1115 ALERT (PA1) are set up; relays are done. Nothing reads DI or ADS1115. [ress_sensors.c](../Core/Src/ress_sensors.c) still uses the old board's channel mapping.

Proposal (waiting for my OK):

- One extra device `io`, so the MQTT format stays the same.
- `ai1`..`ai4`: 0-10 V inputs, value = volts x coefficient + offset, each with name, unit, on/off.
- `di1`, `di2`: 1 = on, 0 = off, read at each log time.
- 4-20 mA comes later (needs an external 500 ohm resistor).

Decisions still open:
1. Is the `io` device and its naming OK?
2. Are on/off inputs enough, or must they **count pulses** (energy or water meter)?

Steps:
1. Decide how `io` fits in the record: use one of the 16 device slots, or a separate section.
2. STM32: DI reading with debounce.
3. STM32: ADS1115 reading without blocking (range +-4.096 V, volts = ADC volts / 0.3); skip a bad channel and report an error code.
4. Settings: web page card, saved on ESP32 and STM32 EEPROM.
5. Put the values in CSV, MQTT, dashboard and console.
6. PC tests, then board test with a known voltage on each input.

### Not in any phase yet
- Up to 10 commands from MQTT (relays and Modbus writes)
- Reading the 3 RS485 ports at the same time (now one after another)
- Sending error codes over MQTT (needs my approval, it adds a new key)
- Web page login (skipped)

## 8. Hardware notes to check

- **RS485 modules:** TX/RX were crossed on RS485-2 (MCU TX must go to module RX). Check ports 1 and 3, fix all in the next PCB.
- **Analog inputs:** clamp diodes D2-D5 look reversed in the schematic. If so, inputs stay below about 1 V. Check before phase 3 testing.
- From the schematic review, not confirmed: I2C pull-ups, pull-up on ESP32 EN, pull-down on BOOT0, "3.3 V" rail calculates to 3.5 V, 5 V regulator heat with LTE.
- Current schematic: `REES Control Only 2.pdf`; LoRa, EC200 and EEPROM sheets come from `sch_rees_pd_2.pdf`.

## 9. Other notes

- Firmware version is still `0.1.0` (STM32, ESP32 and OTA manifest). Raise it before an OTA release.
- Earlier the ESP32 once stopped sending overnight. The watchdog was added, but the cause was never proven. `ESPRST.CSV` on the SD card records resets.
