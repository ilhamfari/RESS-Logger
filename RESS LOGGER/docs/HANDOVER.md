# RESS Logger: handover, notes and plan

Updated 2026-12-15. Read this first in a new chat. Then read [PRD.md](PRD.md) for the requirements, the checked list (section 6) and the unchecked list planned for 2026-12-16 (section 7).

**Keep both files current:** when a task is finished, a board test result comes in, or a decision is made, update this file and `PRD.md`.

## 1. Project in short

A data logger on custom hardware "HW v2", with two programs that talk over UART (460800 baud, frames `$payload*XX`):

- **STM32F407VGT6** (C, HAL, no RTOS): reads Modbus RTU on 3 RS485 ports, controls recording, keeps records in flash, writes CSV to SD card, drives 2 relays, has a USB console.
- **ESP32-S3** (C++, Arduino, PlatformIO): Wi-Fi, MQTT, web page, NTP, OTA. The STM32 watches it and resets it if it stops answering.

The STM32 must keep recording when the ESP32 is down.

The product is a data acquisition unit, data logger and IoT gateway, used for Indomaker.

**The OLED is not used any more** (decided 2026-12-15). Its code is still in the firmware ([display_status.cpp](../ESP32/src/display_status.cpp), `OLED_*` in the ESP32 `config.h`) and drives GPIO8 and GPIO9, which HW v2 gives to LoRa (DIO0, NSS). Remove it before phase 6; not removed yet. Do not add new OLED features.

## 2. Current state

Branch `hw-v2`. Phase 3 (inputs) is not committed yet.

| Done | Tested on the board? |
|---|---|
| Board support and 3 RS485 ports (phases 1 and 2) | Yes. Real meter read on RS485-2 |
| Recording controlled by the STM32, one CSV row per device, flash queue, `SDCOPY ALL` | Yes |
| ESP32 watchdog and `ERR` status | Yes |
| Up to 16 devices, 256 points (64 per device), add and remove in web page | No result reported |
| Time from the RTC without ESP32, time zone setting (default GMT+7) | No result reported |
| Device template download, upload, load, delete | Yes ("work correctly") |
| Phase 3: board analog and digital inputs | **No. Hardware NOT checked yet** (only PC tests and both builds) |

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
| STM32 settings (EEPROM) | [settings_store.c](../Core/Src/settings_store.c): Modbus setup, interval, time zone, relay state, input setup, pulse counters |
| Board inputs | [ress_sensors.c](../Core/Src/ress_sensors.c), [io_config.cpp](../ESP32/src/io_config.cpp) |
| ESP32 link | [esp_bridge.c](../Core/Src/esp_bridge.c), [esp_watch.c](../Core/Src/esp_watch.c), [stm32_uart.cpp](../ESP32/src/stm32_uart.cpp) |
| Console | [at_console.c](../Core/Src/at_console.c): `HELP`, `ERR`, `CHECK`, `SETTIME` (local time), `SDCOPY ALL`, `MB`, `ESPRESET`, `IO` |
| Web page | [index.html](../ESP32/web/index.html), packed into the firmware at build time |
| Web server | [web_server.cpp](../ESP32/src/web_server.cpp) |
| ESP32 storage | Modbus setup `/modbus4.bin`, input setup `/io1.bin` and templates `/tpl/` in LittleFS; other settings in NVS |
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

Part of `build/` is tracked by git, so every STM32 build shows changed files there.

**PC tests** (no board needed) are in [work/pc_tests](../work/pc_tests/). All passed on 2026-12-14.

```
pip install ziglang
python work/pc_tests/run_all.py
```

| Test | Checks |
|---|---|
| `clock` | RTC without ESP32, time zone, local file names |
| `inputs` | Input scaling, 4-20 mA faults, debounce, pulse counters |
| `flash_queue` | Record queue, including power cuts |
| `two_chips` | Setup transfer and 256-value records between STM32 and ESP32 code |
| `web` | Web page actions, template storage and files, real buttons in Chrome |

`ziglang` is only the C compiler for these tests and is not installed in the system Python. The tests also need Node 22+, Chrome, and one ESP32 build (for ArduinoJson).

## 7. Plan

4 phases left, plus the board test of phase 3.

| Phase | What | Needed from me |
|---|---|---|
| 3 | Digital and analog inputs: firmware done | Board test (see below) |
| 4 | TFT display and error information on ESP32 | Display model |
| 5 | 4G/LTE (EC200) with switching to/from Wi-Fi | SIM card, APN |
| 6 | LoRa and CAN | What each one talks to |
| 7 | Ethernet and Modbus TCP (MQTT also on STM32), full tests, OTA test | Test network |

### Phase 3: firmware done, hardware NOT checked

Flash **both** boards together. An old STM32 does not accept an input setup.

How it works:

- One extra device `io` (MQTT format unchanged). It does not use one of the 16 Modbus places. All inputs are **off** by default.
- `ai1`..`ai4` (AIN0..AIN3): off, 0-10 V or 4-20 mA. The user types the value at the low and high end. 8-sample average.
- 4-20 mA needs a shunt from the input terminal to GND (250 ohm 0.1 % proposed, value is a setting). **Not fitted yet; I will add it later.** Below 3.6 or above 21 mA the value is left out and `E0504` is shown.
- `di1` (PA5), `di2` (PA6): off, on/off or pulse counter, optional invert. Total = pulses / pulses per unit, start value settable on the web page. Up to 25 pulses/s.
- Counts are kept in RTC backup registers (battery BT1) and copied to EEPROM every 5 minutes. Pulses while the logger is off or restarting are lost.
- Setup: card "Board inputs" on the Devices page, saved without reboot. CSV file `YYMMDD_I.CSV`. Console command `IO`.
- The relays can switch external things. Switching them automatically from an input value is not built.

**Board test (not done):**

1. Both DI read "not active" with nothing connected (needs the internal pull-up), then "active" with a signal.
2. ADS1115 voltages match a multimeter at 0 V, about 5 V and about 10 V on each AI (`IO` on the console).
3. 4-20 mA with the shunt fitted, and with the wire removed.
4. Counter: known number of pulses; total still there after power off (with and without BT1).
5. Records on SD card, MQTT and dashboard.

### Not in any phase yet
- Up to 10 commands from MQTT (relays and Modbus writes)
- Reading the 3 RS485 ports at the same time (now one after another)
- Sending error codes over MQTT (needs my approval, it adds a new key)
- Web page login (skipped)

## 8. Hardware notes to check

- **RS485 modules:** TX/RX were crossed on RS485-2 (MCU TX must go to module RX). Check ports 1 and 3, fix all in the next PCB.
- **Analog inputs:** F1-F4 fuse, 100R series, 175k/75k divider (x0.3), TLV9004 buffer, ADS1115. Clamp diodes D2-D5 (11 V) are drawn correctly. No shunt on the board. J11 pin 1 is GND, pins 2-5 are AI1-AI4; P1 pins 3-6 are the same inputs.
- **Digital inputs** are inputs only (PC817). Never fit both supply jumpers of one connector (JP17+JP18, JP22+JP25, JP23+JP24). 24 V on a DI puts about 0.4 W on the 1K2 resistors.
- **Relay terminals** J19/J20: pin 2 common, pin 1 normally open, pin 3 normally closed.
- From the schematic review, not confirmed: I2C pull-ups, pull-up on ESP32 EN, pull-down on BOOT0, "3.3 V" rail calculates to 3.5 V, 5 V regulator heat with LTE.
- Current schematic: `REES Control Only 2.pdf`; LoRa, EC200 and EEPROM sheets come from `sch_rees_pd_2.pdf`.

## 9. Other notes

- [PRD.md](PRD.md) is written for the team and lecturer, in simple English. An online copy for comments: https://claude.ai/artifact/3QDL1vx4zxMFQBQcEdUN68. The file in the repo is what a new chat reads.
- Firmware version is still `0.1.0` (STM32, ESP32 and OTA manifest). Raise it before an OTA release.
- Earlier the ESP32 once stopped sending overnight. The watchdog was added, but the cause was never proven. `ESPRST.CSV` on the SD card records resets.
