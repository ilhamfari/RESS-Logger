# RESS Logger: handover, notes and plan

Updated 2026-12-18. Read this first in a new chat. Then read [PRD.md](PRD.md) for the requirements, the checked list (section 6) and the unchecked list planned for 2026-12-16 (section 7).

**Keep both files current:** when a task is finished, a board test result comes in, or a decision is made, update this file and `PRD.md`.

## 1. Project in short

A data logger on custom hardware "HW v2", with two programs that talk over UART (460800 baud, frames `$payload*XX`):

- **STM32F407VGT6** (C, HAL, no RTOS): reads Modbus RTU on 3 RS485 ports, controls recording, keeps records in flash, writes CSV to SD card, drives 2 relays, has a USB console.
- **ESP32-S3** (C++, Arduino, PlatformIO): Wi-Fi, MQTT, web page, NTP, OTA. The STM32 watches it and resets it if it stops answering.

The STM32 must keep recording when the ESP32 is down.

The product is a data acquisition unit, data logger and IoT gateway, used for Indomaker.

**The OLED is not used any more** (decided 2026-12-15). Its code is still in the firmware ([display_status.cpp](../ESP32/src/display_status.cpp), `OLED_*` in the ESP32 `config.h`) and drives GPIO8 and GPIO9, which HW v2 gives to LoRa (DIO0, NSS). Remove it before phase 6; not removed yet. Do not add new OLED features.

## 2. Current state

Branch `hw-v2`. Phase 3 firmware is committed (`2701dad`). Later web page edits (Analog-Digital page layout, no green card line, centered menu labels) are not committed yet.

| Done | Tested on the board? |
|---|---|
| Board support and 3 RS485 ports (phases 1 and 2) | Yes. Real meter read on RS485-2 |
| Recording controlled by the STM32, one CSV row per device, flash queue, `SDCOPY ALL` | Yes |
| ESP32 watchdog and `ERR` status | Yes |
| Up to 16 devices, 256 points (64 per device), add and remove in web page | No result reported |
| Time from the RTC without ESP32, time zone setting (default GMT+7) | No result reported |
| Device template download, upload, load, delete | Yes ("work correctly") |
| Phase 3: board analog inputs | **Yes (15 Dec 2026, user): analog works.** 4-20 mA not tested (no shunt) |
| Phase 3: board digital inputs DI1, DI2 | **No. Hardware NOT checked yet** |
| Settings backup in the STM32 EEPROM, so a replaced ESP32 gets everything back (section 9) | **PC test passes. Built for both boards, NOT flashed, no board result yet** |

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
- **A new or erased ESP32 never overwrites what the STM32 holds** (setup, settings, names). Only a strictly higher revision pushes (section 9).
- Flash **both boards together** after 18 Dec 2026: the ESP32 now asks the STM32 for its stored setup at boot.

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
| ESP32 storage | Modbus setup `/modbus4.bin`, input setup `/io1.bin` and templates `/tpl/` in LittleFS; other settings in NVS. **All of it is also kept in the STM32 EEPROM** (section 9) |
| Settings backup | [restore.cpp](../ESP32/src/restore.cpp) (boot logic), [restore_logic.h](../ESP32/include/restore_logic.h) (who wins), [backup_blob.cpp](../ESP32/src/backup_blob.cpp) (blob formats), `Backup_*` in [settings_store.c](../Core/Src/settings_store.c), `BK*`/`CFGGET`/`IOGET` frames in [esp_bridge.c](../Core/Src/esp_bridge.c) and [stm32_uart.cpp](../ESP32/src/stm32_uart.cpp) |
| 4G module (EC200) | [ec200.cpp](../ESP32/src/ec200.cpp), [ec200_parse.h](../ESP32/include/ec200_parse.h) (AT answer parser, PC-testable), settings in `SystemConfig` ([nvs_config.h](../ESP32/include/nvs_config.h)), web page menu "4G LTE" |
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

**PC tests** (no board needed) are in [work/pc_tests](../work/pc_tests/). All passed on 2026-12-18 (including the new settings backup scenarios in `two_chips`).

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

4 phases left, plus the rest of the phase 3 board test (digital inputs, 4-20 mA).

| Phase | What | Needed from me |
|---|---|---|
| 3 | Digital and analog inputs: firmware done, analog checked on the board | Digital board test, shunt for 4-20 mA |
| 4 | TFT display and error information on ESP32. **Done last, after phase 7** (decided 2026-12-15) | Display model |
| 5 | 4G/LTE (EC200) with switching to/from Wi-Fi. Step 1 done on the board; step 2 (web page, settings) built, not flashed | Telkomsel SIM |
| 6 | LoRa and CAN | What each one talks to |
| 7 | Ethernet and Modbus TCP (MQTT also on STM32), full tests, OTA test | Test network |

### Phase 3: firmware done, analog checked on the board, digital NOT checked

Flash **both** boards together. An old STM32 does not accept an input setup.

How it works:

- One extra device `io` (MQTT format unchanged). It does not use one of the 16 Modbus places. All inputs are **off** by default.
- `ai1`..`ai4` (AIN0..AIN3): off, 0-10 V or 4-20 mA. The user types the value at the low and high end. 8-sample average.
- 4-20 mA needs a shunt from the input terminal to GND (250 ohm 0.1 % proposed, value is a setting). **Not fitted yet; I will add it later.** Below 3.6 or above 21 mA the value is left out and `E0504` is shown.
- `di1` (PA5), `di2` (PA6): off, on/off or pulse counter, optional invert. Total = pulses / pulses per unit, start value settable on the web page. Up to 25 pulses/s.
- Counts are kept in RTC backup registers (battery BT1) and copied to EEPROM every 5 minutes. Pulses while the logger is off or restarting are lost.
- Setup: own page **Analog-Digital** in the side menu (the Devices page stays Modbus only). 4 analog cards (green, with a meter) and 2 digital cards (blue, ON/OFF or count), always shown. One "Save inputs" button saves all six, no reboot. CSV file `YYMMDD_I.CSV`. Console command `IO`.
- The relays can switch external things. Switching them automatically from an input value is not built.

**Board test result (15 Dec 2026):** the analog inputs work (user report, no voltage numbers written down). Digital inputs: not checked yet. 4-20 mA: not tested, the shunt is not fitted.

**Board test list (open items are 1, 3, 4 and 5; step 2 is done):**

1. Both DI read "not active" with nothing connected (needs the internal pull-up), then "active" with a signal.
2. ADS1115 voltages match a multimeter at 0 V, about 5 V and about 10 V on each AI (`IO` on the console).
3. 4-20 mA with the shunt fitted, and with the wire removed.
4. Counter: known number of pulses; total still there after power off (with and without BT1).
5. Records on SD card, MQTT and dashboard.

Web page preview (fake data, no board): `python work/webui-preview/make_preview.py`, then open `work/webui-preview.html` in a browser. It needs `python work/pc_tests/run_all.py web` to have run once.

Next for the Devices page: "+ Add device" gets a type choice (RS485, Modbus TCP, CAN). Only RS485 exists now; Modbus TCP and CAN are hidden until phases 6 and 7.

### Phase 5: EC200 4G/LTE (step 1 done, step 2 built and not flashed)

**Step 1 state (15 Dec 2026):** built, ESP32 firmware compiles. Not flashed, no board result yet.

- New: [ec200.cpp](../ESP32/src/ec200.cpp), [ec200.h](../ESP32/include/ec200.h) and [ec200_parse.h](../ESP32/include/ec200_parse.h) (AT answer parser, no Arduino code, made for a PC test). EC200 pins are in `config.h`. The old buzzer code and `BUZZER_PIN` are removed.
- ESP32 console commands (USB serial of the ESP32): `LTE` (status: module, SIM, MCC+MNC, registration, operator, band, signal), `LTE ON`, `LTE OFF`, `LTE AT <command>`, `LTE PWR H|L` (one PWR pulse), `LTE RST`. The module stays off at boot until `LTE ON`. The commands block the ESP32 loop for a few seconds (up to about 25 s for `LTE ON`); the STM32 heartbeat and watchdog are kept fed.
- `LTE ON` first checks whether the module already answers `AT`. If not, it pulses PWR active-high, then active-low, and reports which one worked. PWR idles in high impedance (GPIO45 is a strapping pin).
- **Not tested yet:** the parser has no PC test (no C++ compiler on this PC; add one to `work/pc_tests` in step 5). The AT commands used (`QCSQ`, `QNWINFO`, `QCCID`, `QPOWD`) are from memory of the Quectel manual; check the real answers on the board.
- **Board result (15 Dec 2026, user): step 1 works.** The module was already on, so `LTE ON` printed "already on". Who turned it on is not known (the earlier `LTE ON` never reached the ESP32 because the monitor sent no line ending). `LTE` showed: EC200U, revision EC200UEUAAR03A22M08, SIM READY, registered on Telkomsel (MCC+MNC 51010), LTE band 40 (TDD), CSQ 24 = -65 dBm, RSRP -94 dBm, RSRQ -10 dB, 3 of 4 bars. The EC200U reports the QCSQ RSSI without the minus sign; the parser now makes it negative (rebuilt, not flashed). Console tip: the serial monitor line ending must be "New Line" or "CR+LF", not "None".
- `LTE OFF` works (QPOWD, "powered down"). **After it, `LTE ON` does not bring the module back:** PWR pulses active HIGH and active LOW (800 ms each) got no answer (user, 15 Dec 22:31 and 22:41). Removing and re-applying the power boots the module. Multimeter (user): PWR pin reads 4.8 V (= VIN) with the module on, so the breakout pulls PWR up to its supply; at first plug-in it read 0.8 V with all LEDs off. LEDs: green solid = power, red = on when the module answers AT, green blinking = probably network status (not confirmed).
- **Finding (user, 15 Dec):** with the ESP32 in download mode all EC200 LEDs go off; after an ESP32 reset they come back on. So the breakout's **PWR pin is a power-enable level, not a key pulse**: the breakout pulls it up to its supply (4.8 V), the ESP32 GPIO45 pulls it low at reset and in download mode. High = module on, low = off. After `QPOWD` a short pulse cannot restart it; cutting the power (PWR low for some seconds) and releasing it should.
- **Rebuilt (not flashed):** GPIO45 is now always driven (high = on, low = off); it was floating, so it saw 4.8 V (J14 pin 4 goes straight to ESP32 pin 26, no resistor; the pin is not 5 V tolerant). `LTE ON` = if no answer, PWR low 3 s then high, wait up to 20 s. `LTE OFF` = `QPOWD`, then PWR low. `LTE PWR L [ms]` = PWR low for ms (default 3000) then high; `LTE PWR H` = high. `LTE RST [ms]` unchanged.
- **Consequence:** every ESP32 reset (STM32 watchdog reset, OTA, download mode) cuts the module power for a moment. Normal in practice, but it must be remembered for the link manager.
- **Board result (user, 15 Dec 23:02): power control works.** `LTE OFF` = "powered down", all LEDs off. `LTE ON` = no answer, PWR low 3 s, module answers 5 s later, all LEDs on. J14 pin 6 (RST) and pin 7 (SLEEP) read 0 V with the module on, so no over-voltage on GPIO46. RST idles low, so the reset is probably active HIGH; `LTE RST` now pulses high (rebuilt, not tested). Pin 7 is driven low by the ESP32, so its 0 V says nothing.
- Bug seen in that run: `LTE` right after boot showed shifted answers (late `OK` lines from the polling `AT`). Fixed by draining the UART until it is quiet before commands (rebuilt, not flashed). "No Service" right after boot is normal; the module needs some seconds to register.
- **Board result (user, 15 Dec 23:09): the answer mix-up is fixed; power cycle works again.** `LTE OFF` then `LTE ON`: module answers after 5 s, "SIM busy" for the first seconds, then registered on Telkomsel again about 10 s later (band 1, CSQ 26 = -61 dBm, RSRP -91, 3 of 4 bars). The band changes between runs (8, 1, 40); that is normal.
- Bug found in that run and fixed (rebuilt, not flashed): `LTE OFF` right after an ESP32 boot did nothing ("does not answer"), because the UART was not open yet. It now opens the UART first, and cuts PWR even if the module does not answer.
- **Step 1 is done** once the `LTE OFF` fix is flashed. Still open: a cold power-up of the whole board (the module should come up by itself, because init() sets PWR high).
- Original board test for step 1: flash the ESP32, open its serial console, run `LTE ON`, then `LTE`. Report: which PWR polarity worked, SIM state, operator, signal. Also try a cold power-up of the whole board.

Plan (before step 1):

Order of work: phase 3 board tests, 5, 6, 7, then 4 (TFT).

Hardware (from the PCB file, J14 is a 7-pin header for the breakout module):

| J14 | Net | ESP32 |
|---|---|---|
| 1 | GND | |
| 2 | EC20_TX | GPIO15 (ESP TX, to module MRX) |
| 3 | EC20_RX | GPIO16 (ESP RX, from module MTX) |
| 4 | PWR_KEY | GPIO45 (strapping pin) |
| 5 | 5V_GSM | +5 V via jumper JP15, power LED |
| 6 | RST_EC200 | GPIO46 (strapping pin) |
| 7 | SLEEP_EC200 | GPIO47 |

- Module: Quectel EC200U-EU on a breakout with its own SIM slot. The module takes 5-12 V (a 12 V feed would reduce 5 V regulator heat; optional, not needed for first tests).
- **Checked on the board (15 Dec 2026, user):** ESP32 still boots with the EC200 plugged in and after pressing reset (GPIO45/46 strapping is OK); breakout UART is 3.3 V. No wiring change needed.
- `BUZZER_PIN 15` in the ESP32 `config.h` is the same pin as EC200 TX. Remove the buzzer code (like the OLED).
- Not yet known: polarity of the breakout PWR pin (find out in step 1).

Decisions (15 Dec 2026):

- The Arduino core in use (2.0.6) has no PPP. Use the module's own TCP socket over AT commands (`QIOPEN`, `QISEND`, `QIRD`), wrapped as an Arduino `Client`. The MQTT code and payload stay the same. The module's built-in MQTT is not used (small packet limit, our payload can reach 16 KB).
- Link mode on the web page: Wi-Fi only, LTE only, Wi-Fi then LTE, LTE then Wi-Fi. LTE can be the main link. Factory default: Wi-Fi first. The setup access point stays on in every mode.
- Failover: switch after the broker is unreachable for N minutes (default 5), check the first link again every M minutes. Records stay in the STM32 queue.
- APN: **default Auto**. Auto reads the APN the network gives at attach, then falls back to a small table by operator code (Telkomsel, Indosat, XL, Tri, Smartfren). Manual: APN, user, password, auth (none, PAP, CHAP). First test: Telkomsel.
- Signal (bars, dBm, operator, network type, registration) shows on the web page and the console command `LTE`. **Not added to MQTT** (the format stays unchanged). The TFT will show it later.
- Time: network time from the module when Wi-Fi is not the link. MQTT still waits for a valid clock.
- Not over LTE: OTA update (use the web upload) and the HTTP time fallback.
- Error codes for no module reply, no SIM, not registered, no data (range E22xx, to be fixed in step 5).

**Step 2 state (15 Dec 2026): built, ESP32 compiles, web page checks pass on the PC. Not flashed, no board result yet.**

- `EC200::process()` (in the main loop) is a state machine: off, starting, ready, restarting, failed. Starting waits for `AT` up to 40 s, then cuts PWR for 3 s and tries again (3 tries, then gives up and retries after 10 minutes). In ready it reads one AT command per loop pass: module revision, SIM, MCC+MNC, registration (LTE then 3G/2G), operator, network type and band, CSQ, QCSQ. A cycle repeats every 15 s (every 5 s until registered). Four silent commands in a row count as a hang and restart the module.
- Link mode and APN are saved in NVS (`lk_mode`, `apn_auto`, `apn_auth`, `apn`, `apn_usr`, `apn_pwd`), see `SystemConfig`. Link mode numbers: 0 Wi-Fi only, 1 Wi-Fi then LTE (**default**), 2 LTE then Wi-Fi, 3 LTE only. Never renumber. APN: Auto is the default. Boards updated from old firmware get the defaults.
- At boot, link mode 0 keeps PWR low (module off); modes 1 to 3 switch the module on. Changing the mode on the web page applies at once, without a restart (mode 0 powers the module down with `QPOWD`, which takes about 2 s).
- Web page: new menu page **4G LTE** (link mode, live signal card, APN settings, one Save button, no reboot) and a signal chip in the page header (bars and operator). `POST /api/lte` saves; `/api/config` carries the settings; `/api/status` carries `lte`. APN text is limited to plain characters (no quotes, backslash or spaces), because it will go into an AT command in step 3. An empty APN password box keeps the stored one.
- The MQTT payload is not changed and the signal is not sent over MQTT. The link mode does not switch MQTT yet: MQTT still uses Wi-Fi only (steps 3 and 4).
- Console `LTE ...` commands still work as manual overrides until the next reset. `ERR` now shows one line for the 4G module.
- Tests: `node work/pc_tests/web/check_page.js ESP32/web/index.html` passes (new 4G checks included). The full `run_all.py web` was not run (needs `ziglang`, not installed). The preview (`work/webui-preview`) has a fake 4G module.
- Board test for step 2: flash the ESP32 (flash the STM32 too only if it changed; it did not). Open the web page, menu **4G LTE**: the chip and the card show Telkomsel and the bars within about 20 s of a boot. Change the mode to "Wi-Fi only": the module should power down and the LEDs go off; back to a mode with 4G: the module starts again. Switch APN to Manual with a wrong APN and save, then back to Auto (it is only stored in this step). Reload the page: settings stay. Reboot the ESP32 in "Wi-Fi only" mode: the module stays off.

Steps: 1. power-on and UART bring-up from a console command (PWR pulse, `AT`, SIM, signal). 2. Signal and operator on the web page, APN settings. 3. Socket client and MQTT over LTE, LTE-only mode. 4. Link manager with failover, network time. 5. Error codes, PC test of the AT parser, board test.

### Next steps (for the next chat)

0. **Board test of the settings backup** (list in section 9 and `PRD.md` section 7). Flash both boards. Nothing of it is tested on hardware yet.
1. Digital inputs board test (DI1, DI2, counter), then fill in the result here and in `PRD.md`.
2. Fit the shunt, then test 4-20 mA and the `E0504` broken-wire error.
3. Devices page: "+ Add device" type choice (RS485, Modbus TCP, CAN). Planned, not built.
4. Optional: up to 10 commands from MQTT (relays and Modbus writes). Not built.
5. Commit the web page edits (the user commits).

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

## 9. Settings backup in the STM32 EEPROM (built 18 Dec 2026, not flashed)

**Why:** on 18 Dec the user replaced the ESP32 (a power-line problem) and found Wi-Fi, broker, board ID and the sensor setup gone. Code check: Wi-Fi, MQTT, board ID, topics, OTA URL, 4G and the interval lived only in the ESP32 NVS. The Modbus setup, input setup and device names lived only in the ESP32 LittleFS plus a keys-only copy in the STM32. Worse, the new ESP32 sent its factory defaults at boot (and the interval, time zone and relay states in the heartbeat and at boot), and the STM32 stored them over the user's setup. The user's rule: everything must be in the EEPROM.

**What was built**

- **STM32 EEPROM:** two backup areas below the input setup (`BACKUP_NET` 2 KB, `BACKUP_NAMES` 10 KB, 64-byte header each: magic, stamp, FNV-1a checksum, length). The STM32 does not read them. A write clears the header first and writes it last, and reads the data back before it does. A power cut leaves no valid copy, never half of one. Layout is checked by `_Static_assert` (the 16 devices and 256 points still fit, nothing was reduced).
- **Frames (ESP32 asks, STM32 answers):** `CMD,BKPUT/BKDAT/BKEND` (write), `BKINFO` and `BKRD` (read, answers `BKI`, `BKD`), `CMD,CFGINFO` and `CFGGET,<slot>` (answers `CFGR,INFO/DEV/PT/END`), `CMD,IOGET` (answers `CFGR,IO`, `IOEND`). Floats go as 32-bit hex. Values are hex in the backup frames, so commas in passwords are safe. Every frame is stop-and-wait.
- **`NET` backup** (tag-length-value, new tags can be added): Wi-Fi, MQTT, board ID, topics, interval, time zone, OTA URL, link mode, APN. Stamp = `SystemConfig::revision`, which counts web saves (0 = factory defaults; an NVS from the old firmware counts as 1).
- **`NAMES` backup:** display names and template names of the 16 devices, labels and units of all points, labels and units of the 6 inputs. Stamp = Modbus setup revision. The STM32 setup (keys, registers, scales) is the other half; `sendModbusConfig` now also sends the points of **disabled** devices, so they survive a swap.
- **Who wins** ([restore_logic.h](../ESP32/include/restore_logic.h)): setup: only a strictly higher revision wins; an STM32 that does not answer means "send nothing, try again" (retries slow down to 5 min). Settings: same, but with an equal revision and different content the STM32 wins. A new ESP32 holds revision 0, so it always takes the STM32's copy.
- **While waiting:** a new ESP32 with a silent STM32 sends interval 0 and no time zone in the heartbeat (the STM32 ignores both), sends no setup, and does not push relay states. A web save always wins: it raises the revision, sends the setup and writes the backup. A setup saved while the STM32 was away is flagged in NVS (`su_unsent`) and still wins later.
- **Relays:** the ESP32 sends its NVS relay states at boot only if it ever stored one. A new ESP32 sends nothing, so the user's relays keep the state the STM32 restored from its own EEPROM.
- **Not stored:** inputs that are switched off (restored with factory values; names and units do come back), passwords are plain text (like NVS).
- **PC test** (`two_chips`, 18 Dec): decision table, blob formats, replaced ESP32, silent STM32, damaged settings copy, damaged names copy, newer ESP32, setup saved while the STM32 was away, power cut during a backup write, two new boards, an upgrade from the old firmware. The harness got an in-memory NVS, the new sources and `stm_shim.c` helpers. `ziglang` was installed in a scratch virtual environment, not in the system Python. One old check needed `delay(5)` (a fake-clock artifact).
- **Board test list:** see `PRD.md` section 7, "Replaced ESP32".

## 10. Other notes

- [PRD.md](PRD.md) is written for the team and lecturer, in simple English. An online copy for comments: https://claude.ai/artifact/3QDL1vx4zxMFQBQcEdUN68. The file in the repo is what a new chat reads.
- Firmware version is still `0.1.0` (STM32, ESP32 and OTA manifest). Raise it before an OTA release.
- Earlier the ESP32 once stopped sending overnight. The watchdog was added, but the cause was never proven. `ESPRST.CSV` on the SD card records resets.
