# RESS Logger: handover, notes and plan

Updated 2026-12-18 (Ethernet step 1 added). Read this first in a new chat. Then read [PRD.md](PRD.md) for the requirements, the checked list (section 6) and the unchecked list planned for 2026-12-16 (section 7).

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
| Settings backup in the STM32 EEPROM, so a replaced ESP32 gets everything back (section 9) | **Yes (18 Dec 2026, user: "it worked properly")** |
| Phase 7 Ethernet, step 1: W5500 auto-connect, DHCP + fixed address, web page "Ethernet" (section 11) | **PC tests pass. Built for both boards, NOT flashed, no board result yet** |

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
| Console | [at_console.c](../Core/Src/at_console.c) (STM32 USB): `HELP` lists everything, grouped. `NET`, `ETH ...`, `ERR`, `CHECK`, `SETTIME` (local time), `SDCOPY ALL`, `MB`, `ESPRESET`, `IO`, `METER`, `INV`, `RELAY`, `LOG`. The ESP32 has its own console on its USB port: `HELP`, `NET`, `WIFI ON/OFF`, `ERR`, `LTE ...`. **When you add a command, add it to `HELP` too** (user request, 18 Dec) |
| Web page | [index.html](../ESP32/web/index.html), packed into the firmware at build time |
| Web server | [web_server.cpp](../ESP32/src/web_server.cpp) |
| ESP32 storage | Modbus setup `/modbus4.bin`, input setup `/io1.bin` and templates `/tpl/` in LittleFS; other settings in NVS. **All of it is also kept in the STM32 EEPROM** (section 9) |
| Ethernet | [ethernet.c](../Core/Src/ethernet.c), [eth_config.h](../Core/Inc/eth_config.h), `Settings_LoadEth` in `settings_store.c`, `ETHGET` / `ETHCFG` in `esp_bridge.c`, `ethernetGet` / `ethernetSet` in `stm32_uart.cpp`, page "Ethernet" in `index.html` |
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
| `ethernet` | Ethernet state machine: no chip, cable in and out, DHCP, fixed address, setting checks |
| `two_chips` | Setup transfer and 256-value records between STM32 and ESP32 code, settings backup, Ethernet frames |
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
| 7 | Ethernet (**started, user moved it ahead of phase 6 on 18 Dec**), then Modbus TCP, full tests, OTA test. MQTT over Ethernet goes through the ESP32 (tunnel), not on the STM32 | Test network |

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

00. **Board test of Ethernet step 1** (list in section 11 and `PRD.md` section 7). Flash both boards. Then step 2, the tunnel (section 11).
0. Settings backup: user reported it works (18 Dec). The detailed list in `PRD.md` section 7 is not written down as checked.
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

## 9. Settings backup in the STM32 EEPROM (built 18 Dec 2026; user reported it works)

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

## 11. Ethernet (phase 7, started 18 Dec 2026; step 1 built, not flashed)

**Decisions (user, 18 Dec):**

- Ethernet **connects by itself** whenever a cable with a link is plugged in. No link-mode setting. Priority: Ethernet first, then the Wi-Fi and 4G link mode.
- DHCP, plus an optional fixed address (backup when the router gives none, or "fixed only").
- **Design changed 18 Dec (user chose "bridge"): the STM32 passes raw Ethernet frames, the ESP32 gets its own Ethernet interface.** The first idea, a TCP tunnel to the ESP32 web server, was dropped: the Arduino `WebServer` only reads real sockets, so the tunnel has to connect to the ESP32 itself over loopback, and big replies (the page about 15 KB, the settings JSON tens of KB) stall the web server because the loopback buffer is about 11 KB; fixing it needs a second task, large buffers and an own lost-frame protocol. With the frame bridge the ESP32 is a normal host on the LAN (own MAC and IP from the router): web server, MQTT, NTP, mDNS and OTA work unchanged, TCP repairs lost frames, and the lwIP route priority gives "Ethernet first, Wi-Fi as backup". Cost: two IPs on the LAN (STM32 for `ETH`, ping and later Modbus TCP; ESP32 for page and MQTT), about 20 KB/s over the UART (page about 1 s, 1.2 MB OTA about 1 min), the UART carries LAN broadcasts (filter later). One web server and one MQTT client stay. The STM32 keeps recording when the ESP32 is down.
- **Option kept for later (user's idea):** the STM32 serves the web page itself from its flash and forwards only the API requests. Not chosen: it still needs the request pass-through, needs two copies of the page, and every page change means reflashing the STM32 (no OTA there).
- The web page stays open (no login) for now; the user adds a login later.

**Hardware (schematic `REES Control Only 2` checked 18 Dec):** one W5500 Mini module on the shared SPI bus (SPI_SCK, SPI_MISO, SPI_MOSI, same nets as SD and flash). CS PB12, INT PC4, **RST PC5**. **PC3 is the ESP32 reset (EN)**, not the W5500. The SPI nets appear on the top sheet by name, so they join the shared bus directly. The source of the `3V3_ETH` supply was **not traced**: measure 3.3 V at the module.

**Step 1 built (STM32 + ESP32 page), PC tests pass:**

- [ethernet.c](../Core/Src/ethernet.c) in the main loop: chip start (retry every 10 s, E0601 if missing; **no cable is not an error**), link check every second, link must stay up 2 s, then DHCP. No lease in 15 s and a fixed address set: that address ("fallback", shown on the page). "Fixed only" skips DHCP. Cable out: address cleared, state "no cable", everything restarts at the next plug-in. After a fallback the router is asked again only after a cable flap or a changed setting. MAC from the chip unique ID (`02:52:...`). DHCP uses socket 7.
- Setting (`Eth_Config_t`, [eth_config.h](../Core/Inc/eth_config.h)) is stored in the STM32 EEPROM at 0x60 (the STM32 owns it; the ESP32 reads and writes it). Checked: mask, gateway in the same network, no broadcast or loopback address.
- Console: `ETH`, `ETH DHCP`, `ETH STATIC ip mask gw [dns]`, `ETH FALLBACK ip mask gw [dns]`.
- UART: `$ACK,STAT` gets `,<state>,<ip>` appended (an old ESP32 ignores it); `CMD,ETHGET` answers `ETH,...`; `CMD,ETHCFG,<mode>,<ip>,<mask>,<gw>,<dns>` answers `ACK,ETHCFG` or `ERR,ETHCFG,<reason>`.
- ESP32: `/api/ethernet` (GET, POST), `eth` in `/api/status`, web page **Ethernet** (status, mode, fixed address boxes) and a header chip `ETH <ip>`.
- The SPI bus needs no new lock: the main loop is the only user and `spi_bus.c` already switches the clock and warns on chip-select conflicts (`E1201`). All Ethernet calls are short and non-blocking.
- PC tests: new group `ethernet` (state machine with a fake W5500 and fake DHCP), new frame checks in `two_chips`, new Ethernet page checks in `web`.

**Added the same day (user request): see which link is used, and switch the router Wi-Fi off. PC tests pass, not flashed.**

- Console `NET` on **both** consoles: Wi-Fi (router) state, SSID, IP and signal; setup Wi-Fi IP and clients; Ethernet state and IP; 4G; MQTT; web page addresses. The STM32 gets the Wi-Fi facts from a new line `STAT,NET,<wifi enabled>,<wifi up>,<wifi ip>,<ap ip>,<mqtt>,<4G state>` sent with every heartbeat (an old STM32 ignores it).
- ESP32 console `WIFI`, `WIFI ON`, `WIFI OFF`. The web page **Settings** has a switch "Connect to the router". Off: the ESP32 disconnects and stops retrying; **the setup Wi-Fi (access point) stays on**, so the page can always be opened. The choice is stored (NVS, revision, backup NET tag 20), so a replaced ESP32 gets it back. The Wi-Fi scan is refused while it is off. While no link is up the data waits in the STM32 queue.
- Dashboard card **Connection**: Wi-Fi, Ethernet, 4G, setup Wi-Fi, and "Data goes out over" (Wi-Fi only for now).
- Not done: turning the setup access point itself off (wait until the web page works over Ethernet, step 2).

**STM32 restarts and the USB port disconnects (user log, 18 Dec; cause NOT yet proven).** The log shows the STM32 timer restarting from 0 each time the COM port comes back, so the STM32 itself restarts (the ESP32 stayed up, uptime 219 s). Checked: the real stack is about 58 KB (the linker's 1 KB is only a link check), so a stack overflow is unlikely; the ESP32 did not restart, so a shared power dip is unlikely. Two suspects were fixed without proof: (1) `_write()` in `usb_cdc_stdio.c` could wait 100 ms per log line when the PC reads the port slowly; a burst then passes the 0.5 s watchdog (IWDG prescaler 4, reload 4095). It now waits at most 20 ms, then drops output for 300 ms, and feeds the watchdog while waiting. (2) the DHCP buffer was 600 bytes, but the library reads whatever the W5500 holds (up to 2 KB); it is now 2 KB. New: console `ERR` prints "STM32 last restart: <cause>" (watchdog, brown-out, power-on, pin, software). **Result of the first test (user, 18 Dec):** `last restart: software reset`, and with **no cable** the STM32 never restarts. So it is **not** a brown-out and not the watchdog; something requests a reset only while the Ethernet link is up. The project has no call to `NVIC_SystemReset`. To find it, the firmware now keeps breadcrumbs in `.noinit` RAM (`trace.h`, 24 step numbers) and prints `[BOOT   ] steps before it (oldest first): ...` 7 s after every boot (numbers: 10-18 Ethernet, 20-25 ESP32 frames, 30-33 main loop; list in `trace.h`). **Send that line.** The USB-write and DHCP-buffer fixes above stay, but are not proven to matter.

**Cause found (user trail, 18 Dec): the DHCP library.** The last step was 14 (inside `DHCP_run`) with no 15 after it, then a watchdog restart (the earlier "software reset" was only the first boot after flashing). After the router's DHCPACK the library calls `check_DHCP_leasedIP()`: it sends a test packet to the new address and waits for the W5500 ARP timeout (about 1 s), longer than the 0.5 s watchdog; on a conflict it would wait forever for a timer only the caller advances. Fix: the probe is switched off in the vendored `Drivers/W5500/ioLibrary_Driver/Internet/DHCP/dhcp.c` (macro `DHCP_PROBE_LEASED_IP` turns it back on; the router does its own conflict check), and `W5500_BeginBusy()` / the chip-select callback in `w5500_port.c` feed the watchdog for up to 3 s during W5500 waits. Not yet tested on the board. The trail (`trace.h`) and the `[BOOT   ]` lines stay in.

**Board result (user, 18 Dec 18:10): Ethernet step 1 works.** `ETH` shows "connected (DHCP)", IP 192.168.100.90, mask 255.255.255.0, gateway and DNS 192.168.100.1, and the STM32 no longer restarts. Board test items 1, 2 and the restart fix are done. Still open: unplug and replug, `ETH STATIC` and `ETH FALLBACK`, the web page "Ethernet", `NET` and `WIFI OFF`, SPI conflict check (`E1201`), and 3.3 V at the W5500 module.

**If it restarts again, send the `ERR` line.** Watchdog means a stall or fault, brown-out means the 3.3 V rail dips.

**Step 2, the frame bridge, in four stages (board test after each):**

1. **Stage 1 (passed on the board, 18 Dec 2026):** the W5500 raw socket (MACRAW, socket 0, IPv6 blocked, buffers 8 KB receive and 4 KB transmit; DHCP keeps socket 7) opens when the link is stable and closes when the cable goes. Frames are read in `W5500_RawRead` (limited waiting, 4 frames per loop pass, polled every 1 ms), classified in [eth_raw.c](../Core/Src/eth_raw.c) and **only counted, then dropped**. `ETH` shows the counts (for the STM32, broadcast, multicast, other station, ARP, IPv4, IPv6, damaged, most bytes waiting, "nearly full"). `ETH RAW ON|OFF` switches it. The chip's own IP stack (DHCP, ping) is unchanged.
2. **Stage 2 (built, PC tests pass, both firmwares build, not flashed):** frames cross the UART in both directions as hex text. See "Stage 2 design" below.
3. **Stage 3 (on the board: DHCP and gateway work; internet over Ethernet blocked by the loop, fix proposed):** see "Stage 3 design" and the results below.
4. Stage 4 (built, see below): the web page and MQTT over Ethernet, the stored gateway address, the link selector; the old stub `w5500_app.c` is removed (19 Dec 2026).

**Board test for stage 1:** flash the STM32. With the cable in: `ETH` shows "Raw frames: socket open" and the counts rise (ARP and broadcast at least). `ping` the STM32 and watch "for this STM32" rise. Check the "most waiting" number stays far below 8192 and "nearly full" stays 0. Check `ERR`: no restart, no new error; SD logging unchanged. Unplug: "closed (no link)".

**Stage 1 board result (user, 18 Dec 2026):** socket open, 149 frames / 39447 bytes seen, broadcast 42, multicast 107, ARP 13, IPv4 127, IPv6 9, damaged 0, most waiting 419 of 8192, nearly full 0. Good. Still open: ping test ("for this STM32" was 0), unplug/replug, `ERR` check. Stage 2 can start after the ping test.

**Stage 1 ping test (user, 18 Dec 2026): ping works.**

**Stage 2 design (18 Dec 2026).**
- **Frames.** STM32 to ESP32: `$NETF,RX,<frame hex>*XX`. ESP32 to STM32: `$NETF,TX,<frame hex>*XX`. Same `$...*XX` framing and XOR checksum as every other frame, 14 to 1514 bytes (no CRC). Hex doubles the size: about 23 KB/s of frames at 460800 baud, so a full frame takes about 66 ms. Never logged on either console. A damaged frame fails the checksum and is dropped; TCP repairs it later. Later option if speed matters: raise the baud rate on both chips, or Base64.
- **ESP32 MAC.** The ESP32 reports its own MAC (`esp_read_mac(ESP_MAC_ETH)`) with `$CMD,NETMAC,<12 hex>` in every heartbeat (10 s). The STM32 passes frames only while the last report is under 35 s old, so an old ESP32 firmware, a silent ESP32 or `ETHBR OFF` costs no UART time.
- **Filter (STM32, [eth_bridge.c](../Core/Src/eth_bridge.c)).** Passed to the ESP32: frames addressed to the ESP32's MAC; broadcast ARP; broadcast IPv4 UDP to port 68 (DHCP answers). Held back: everything else (multicast, mDNS, IPv6, frames for the STM32's own MAC, other stations). The STM32's own DHCP and ping stay in the W5500 chip.
- **Other way.** `W5500_RawWrite` writes the frame into the raw socket and waits for SEND_OK (bounded). Frames under 60 bytes are padded with zeros. If the cable is out or the chip is busy the frame is counted as "not sent".
- **UART.** STM32 receive ring 1 KB to 8 KB and line buffer 256 B to 3200 B (RAM 88.8 KB of 128 KB now, was 74 KB); ESP32 line buffer 512 to 3200 B. STM32 transmit stays a blocking transmit (watchdog fed, timeout grows with the length), so one full frame blocks the main loop for about 66 ms. The 8 KB ring holds 180 ms of input. If this proves too slow, the next step is interrupt-driven transmit.
- **Counters.** STM32 `ETH`: "Bridge to the ESP32 (stage 2)": its MAC, to the ESP32, failed, held back, from the ESP32, on the cable, not sent, bad, UART bytes lost. ESP32 console `ETHBR`: our MAC, frames from the cable (to our MAC, broadcast, ARP, IPv4, DHCP answers, bad), frames to the cable, probe counts. `ETHBR PROBE`: ARP request "who has <gateway>?" with our MAC and own IP 0.0.0.0, sent on the cable; the router's answer must come back to the ESP32 (the whole way: ESP32, UART, W5500, cable, router, back). `ETHBR ON|OFF|RESET`.
- **Files.** STM32: `eth_bridge.c/h` (new), `esp_bridge.c` (`ESP_Bridge_SendEthFrame`, `HandleNetFrame`, `HandleNetMac`), `ethernet.c` (`Eth_SetFrameSink`, `Eth_RawSend`), `w5500_port.c` (`W5500_RawWrite`). ESP32: `eth_frames.cpp/h` (new), `stm32_uart.cpp` (`sendEthFrame`, `NETF,RX` handler), `gateway_status.cpp` (console), `main.cpp` (MAC). PC tests: `ethernet` (filter, sink, send, hex) and `two_chips` (frames 14/60/342/1514 bytes both ways, bad hex, bad checksum, chip failure, probe and answer).

**Board test for stage 2 (flash both boards, cable in):**
1. STM32 `ETH`: "Bridge to the ESP32: active, its MAC 24:...". "UART bytes lost" stays 0.
2. ESP32 `ETHBR`: "from the cable" rises (ARP and broadcast; wait a minute). "bad" stays 0.
3. ESP32 `ETHBR PROBE`: "answered after N ms. Both ways work." (Some routers do not answer an ARP probe with sender 0.0.0.0; then try again, and look at `ETH`: "from the ESP32 ... on the cable" should rise.)
4. Normal work is unchanged: the web page, MQTT, records and the heartbeat still run; the STM32 does not restart (`ERR`).
5b. `ETHBR DHCP` and `ETHBR DHCP B`: an offer with the router address, "Both ways work".
5. `ETHBR OFF`: after 35 s STM32 `ETH` shows "ESP32 silent" and "to the ESP32" stops rising. `ETHBR ON` brings it back.

**Stage 2 board result (user, 18 Dec 2026), first run.** STM32 to ESP32 works: bridge active with the ESP32's MAC; 64 frames passed (all broadcast ARP), 0 failed, 0 UART bytes lost, 0 bad, 570 held back. ESP32 to cable: `ETHBR PROBE` was handed over and the W5500 sent it ("on the cable 1, not sent 0"), but the router did not answer in 1.5 s. Two possible causes: the router ignores an ARP probe with sender 0.0.0.0, or frames addressed to the ESP32's MAC do not reach the raw socket. (Also seen: "for this STM32" and "other station" stay 0.) To tell them apart, `ETHBR DHCP` was added: a DHCP DISCOVER from the ESP32's MAC (answer addressed to our MAC) and `ETHBR DHCP B` (answer by broadcast). The ESP32 prints the offered address and counts how many answers were addressed to its MAC. The router only reserves the offered address for a short time. PC tests pass; the new ESP32 build needs flashing. If neither DHCP variant is answered, look at `ETH` on the STM32 ("on the cable" rises?) and check the W5500 MAC-filter flag and the chip's own handling of frames for another MAC.

**Stage 2 board result, DHCP test (user, 18 Dec 2026): no answer.** `ETHBR DHCP` and `ETHBR DHCP B` were handed to the STM32 (2 sent, 0 failed) but no offer came back, also not the broadcast one; the ESP32 saw only ARP broadcasts (IPv4 0). So either our frames do not leave the W5500 correctly, or the answers do not reach the raw socket (a hardware UDP socket 7 on port 68, or the chip's own filtering, may take them). Next diagnosis: the STM32 `ETH` now shows "seen on the cable: for the ESP32's MAC N, DHCP answers N" (counted whether or not passed on). Reading: DHCP answers 0 means the router did not answer or the chip does not give them to the raw socket; DHCP answers above 0 with "to the ESP32" not rising means the filter or UART; for the ESP32's MAC above 0 means unicast reaches the raw socket. Also ask for a Wireshark capture on the PC with filter `eth.src == 16:c1:9f:52:06:39` to see whether our frames are on the cable, and a ping to the STM32 followed by `ETH` ("for this STM32").

**Diagnosis result (user, 18 Dec 2026).** After a ping, "for this STM32" is 5, so unicast frames do reach the raw socket (receive side works). After `ETHBR DHCP` and `ETHBR DHCP B`: "seen on the cable: DHCP answers 0", not even a broadcast one, though the router answers the STM32's own DHCP. The STM32 says "from the ESP32 3, on the cable 3" (SEND_OK from the chip). Conclusion so far: our frames most likely do not really reach the cable or the router, even though the chip says they were sent. `W5500_RawWrite` was checked against the library (`wiz_send_data`, SEND, SEND_OK) and looks right. Next: `ETHBR PROBE <ip>` (new, ESP32 only) asks a given address, for example the user's PC (Windows always answers ARP), plus a Wireshark capture on the PC with `eth.addr == 16:c1:9f:52:06:39`. If Wireshark shows nothing from our MAC, the W5500 does not put the frames on the wire: next suspects are the hybrid mode (MACRAW socket 0 next to the chip's own TCP/IP) and the transmit buffer pointer.

**Stage 2 works both ways (user, 18 Dec 2026).** `ETHBR PROBE 192.168.100.13` (the user's PC) was answered in 50 ms: ESP32 -> UART -> W5500 -> cable -> PC -> W5500 -> UART -> ESP32. The earlier "no answer" was the router: it ignores the ARP probe (sender 0.0.0.0, common) and did not answer our DHCP DISCOVER. That DISCOVER was plainer than a real client's (no client id, no host name, UDP checksum 0). It now carries option 61 (client id), 12 (host name "RESS-ETH"), 57 (max size 1500), 55 (mask, router, DNS, lease) and a real UDP checksum (PC test checks it). If the router still does not answer: check its admin page (DHCP pool full, maximum number of clients, MAC filter or "known devices only"). Stage 3 needs a DHCP answer, or a fixed address for the ESP32 as a fallback.

**DHCP test with client options (user, 18 Dec 2026): still no offer** (2 sent, 0 offers, both variants). Remaining difference to the STM32's own request (answered, 548 bytes): ours was 273 bytes, below the 300-byte minimum of RFC 1542. It is now padded to 300 bytes (frame 342). If that is still not answered, the router refuses our MAC (pool full, client limit, MAC filter): check the router admin page, or give the ESP32 a fixed Ethernet address in stage 3.

**Likely cause found (user, 18 Dec 2026): the test network.** The Ethernet cable does not go to the Huawei HG8245H5 (DHCP pool 192.168.100.2-254, server on, nothing wrong there) but to a TP-Link router in **universal repeater mode**, which joins the Huawei by Wi-Fi. A Wi-Fi client link cannot carry foreign MAC addresses like a real cable bridge: the repeater has to translate (MAC NAT / DHCP proxy), and it does so only for what it can learn. Our ARP probe (sender 0.0.0.0) and the DHCP test may be lost there, while the STM32 W5500 and a PC work. The ESP32's Wi-Fi MAC 14:C1:9F:52:06:38 is in the TP-Link list; our bridge MAC 16:C1:9F:52:06:39 is not. This also decides stage 3: it cannot be proven behind this repeater. **Next test: plug the STM32 cable into a LAN port of the Huawei (or a plain switch / the TP-Link in router or AP mode with a wired uplink) and run `ETHBR DHCP` again.** Stage 3 code does not depend on this; its board test needs a real bridge.

**Stage 3 design (18 Dec 2026).** [eth_netif.cpp](../ESP32/src/eth_netif.cpp): an lwIP interface "RESS_ETH" (`esp_netif_new`, custom driver, MAC = the bridge MAC, route priority 120 against 100 for the Wi-Fi station, so Ethernet is the default route while it is up). Transmit: lwIP calls `transmit()` which calls `EthFrames::send` (UART, blocks about 66 ms for a full frame in the lwIP task; this is the natural brake). Receive: `EthFrames` hands each frame for our MAC to `esp_netif_receive` as a heap copy (lwIP frees it, also on failure). `EthNet::tick()` (main loop, 1 s) follows the STM32's cable state from `$ACK,STAT` (state 2 and up, and the bridge on): link up starts DHCP (`esp_netif_action_start/connected`), link down stops it. `ETHBR` shows the address; `ETHBR DHCP` and `ETHBR IP <ip> <mask> [gw [dns]]` choose DHCP or a fixed address (not stored yet); the old raw tests are now `ETHBR DISCOVER [B]` and `ETHBR PROBE [ip]`. `NET` shows "Ethernet (ESP32)". The web server binds to all interfaces and should therefore already answer on the Ethernet address; MQTT follows the default route. What is still missing for stage 4: the web page and status JSON do not show the Ethernet address, MQTT and NTP still check Wi-Fi first, and the fixed address is not stored. The UART transmit buffer of the ESP32 frames is guarded by a mutex (lwIP task and loop task both send).

**Board test for stage 3 (flash the ESP32 only; the STM32 is unchanged; use a network where the cable goes to a real router or switch, not a repeater):**
1. Cable in. ESP32 console: `[ETH] cable: network interface up`. After a few seconds `ETHBR` shows "network interface: up (cable), DHCP, IP 192.168.100.x". If no address after 30 s: `ETHBR IP 192.168.100.200 255.255.255.0 192.168.100.1 192.168.100.1` (pick a free address) and ping it from the PC.
2. Ping the ESP32's Ethernet address from the PC; open `http://<that address>` in a browser: the web page loads.
3. Unplug the cable: `[ETH] no cable`; Wi-Fi and the web page over Wi-Fi are unchanged. Plug in again: the interface comes back.
4. Wi-Fi, MQTT, records and the STM32 (no restart, `ERR`) are unchanged.

**Stage 3 board result (user, 18 Dec 2026, behind the TP-Link repeater).** The interface comes up with the cable (`[ETH] cable: network interface up`). With DHCP: no address (the repeater problem above). With `ETHBR IP 192.168.100.200 255.255.255.0 192.168.100.1 192.168.100.1`: the PC pings 192.168.100.200 (4 of 4, 14 to 132 ms) and `http://192.168.100.200` serves the web page shell ("Loading..."; whether the data then fills in is not confirmed). So the lwIP interface works through the STM32 and the UART. Cable out and in again brought the interface down and up. DHCP is still not proven; test it on a direct cable. **Risk seen:** with Ethernet up and a fixed address behind the repeater, MQTT logged "DNS Failed for ressmqtt.sems.web.id": the Ethernet route has priority 120 and cannot reach the internet there, so MQTT and DNS fail while the cable is in. Stage 4 must switch to Ethernet only when it really reaches the gateway or the internet (and fall back to Wi-Fi), not just when the cable is in.

**Web page stuck on "Loading..." over Ethernet (user, 18 Dec 2026, fixed address behind the repeater).** The page shell (21.9 KB gzipped, so size is not the problem) arrives; the first data request `/api/config` then never completes. Probable cause (not proven): the ESP32 loop is one task; MQTT and DNS requests go out the Ethernet route (priority 120, and lwIP sends everything for the local subnet, including DNS to the router, out the first interface in its list), get no answer behind the repeater, and each attempt waits for seconds, so `WebServerManager::process()` starves. The log showed `DNS Failed for ressmqtt.sems.web.id` while the cable was in. **Fix built (ESP32, not flashed):** `EthNet::tick` now asks the gateway by ARP through the cable (`gatewayCheck` in the lwIP task, 1 request per second). If the gateway has not answered 12 s after the address appeared, the interface is switched off for 60 s (`[ETH] the gateway does not answer through the cable ...`), then tried again; MQTT/DNS then use Wi-Fi. `ETHBR` shows "up, gateway answers" or "SWITCHED OFF for a minute". `ETHBR KEEP ON` skips the check (for testing the web page behind the repeater, but MQTT then breaks while the cable is in). If the page still hangs with the interface healthy, the next suspects are the 66 ms UART blocking per frame and lost frames (STM32 `ETH`: "UART bytes lost", "bad", "not sent").

**TP-Link in WISP mode (user, 18 Dec 2026).** The user cannot reach the Huawei by cable, so the TP-Link was switched from Universal Repeater to WISP (own subnet and DHCP server, NAT). The STM32 got 192.168.1.100 (gateway 192.168.1.1) from it. The ESP32 still got no DHCP answer: "ETHBR: DHCP answers 0", and the STM32 counter "seen on the cable ... DHCP answers 0" stayed 0 although the STM32's own DHCP worked. **Cause (strong evidence): the chip's DHCP client socket 7 (UDP port 68) takes every DHCP frame itself and does not hand it to the raw socket**, so the ESP32 never sees any offer, in any network (this also explains the repeater tests). **Fix built (STM32, not flashed):** the DHCP client is stopped right after the address is in (`StopDhcp` after `DHCP_run`), which frees socket 7; it is started again every 20 minutes (`ETH_DHCP_RENEW_MS`) to renew the address (the library blanks the chip IP for about a second then). While the STM32's own DHCP is still running (first seconds after the cable) the ESP32's DHCP request is not answered; lwIP asks again. PC test added. Please flash the STM32 and test `ETHBR DHCP` on the ESP32.

**Stage 3 works with DHCP (user, 18 Dec 2026, TP-Link in WISP mode).** After the socket-7 fix: `[ETH] address 192.168.1.101 mask 255.255.255.0 gateway 192.168.1.1 (DHCP)`, `[ETH] gateway answers: Ethernet is usable`; `ETHBR`: 55 frames from the cable (29 to our MAC, 9 DHCP answers), 67 to the cable, 0 bad, 0 failed. The gateway wait was raised from 12 s to 20 s (12 s switched it off too early).

**But nothing reaches the internet over Ethernet (user, 18 Dec 2026).** While Ethernet is up, every MQTT attempt logs `DNS Failed for ressmqtt.sems.web.id`. As soon as the gateway check switches Ethernet off, MQTT connects over Wi-Fi at once, so the TP-Link uplink is fine (the earlier guess was wrong). The link also goes "no cable" / "up" every 30 to 60 s, and later the gateway check fails ("frames to our MAC 123") although it passed before. **Cause (from the code):** frames from the STM32 are read only in `STM32UARTBridge::process()`, which runs in the Arduino `loop()`. MQTT's connect (`hostByName`, then TCP connect) blocks `loop()` while it waits for the answer, so the DNS answer sits in the UART buffer and is never handed to lwIP until the wait has timed out: a deadlock for every blocking network call over Ethernet. The same starves `$ACK,STAT` (cable state, 35 s timeout: the "no cable" flaps), the ARP answers for the gateway check, and the web server ("Loading..."). Over Wi-Fi this does not happen because the Wi-Fi driver delivers frames in its own task. **Fix built (ESP32 only, 18 Dec 2026, builds, PC tests pass, not flashed):** in [stm32_uart.cpp](../ESP32/src/stm32_uart.cpp) a task `stm32_rx` (priority 5, core 1, 4 KB stack) reads Serial1 every millisecond (`rxByte`). `NETF,RX` lines are checked and handed to lwIP from that task (`netFrameLine`). All other lines go into a 20 KB ring buffer; `process()` in the loop takes them and calls `handleLine` as before. Serial1's receive buffer went from 24 KB to 8 KB (the task empties it); net heap cost about 8 KB. `ETHBR` shows "other STM32 lines: N lost" (ring full or line over 511 bytes). On the PC there is no task: `process()` feeds `rxByte` directly, so the tests run the same line code. **Board test:** flash the ESP32; with the cable in and Ethernet "gateway answers": MQTT connects (over Ethernet, while Wi-Fi is also up), no more "no cable" flaps, the web page at the Ethernet address fills in, "lost" stays 0, and with `ETHBR KEEP OFF` Ethernet is not switched off.

**UART reader task result (user, 18 Dec 2026):** the web page loads over Ethernet at `http://192.168.1.101` (data fills in). With Wi-Fi out of reach, Ethernet stayed "up, gateway answers" but MQTT stayed disconnected and `ETHBR` showed DNS 0.0.0.0. "other STM32 lines lost" 0, bad 0.

**Ethernet-only internet, clear addresses, ress-gateway.local (built 18 Dec 2026; both firmwares build, PC tests pass, not flashed; flash both boards).** The install site has a cable and no Wi-Fi.
- **Link choice** ([net_link.cpp](../ESP32/src/net_link.cpp)): `NetLink::via()` is Ethernet when `EthNet::usable()` (address and the gateway answers), else Wi-Fi when connected, else none. MQTT, NTP (SNTP and the HTTP fallback), OTA and the LED used to check Wi-Fi only; they now use `NetLink::online()`. When the link changes, MQTT disconnects and reconnects at once over the new one.
- **DNS:** lwIP in IDF 4.4 has one DNS list for all interfaces, and the failing Wi-Fi retries clear it. `eth_netif.cpp` keeps the DNS Ethernet got (DHCP or fixed; none: the gateway) and puts it back while Ethernet is usable and Wi-Fi is not connected; 8.8.8.8 is set as the second server. `ETHBR` shows the DNS really in use.
- **Addresses.** The device has four: 192.168.1.101 ESP32 over Ethernet (web page, MQTT: the one to open), 192.168.1.100 the STM32's W5500 (ping only, the logger chip), 192.168.1.103 ESP32 Wi-Fi (when connected), 192.168.4.1 setup Wi-Fi. The page header chip and the "Ethernet" row now show the ESP32 address, with "(logger chip 192.168.1.100)" in grey; "Data goes out over" shows the real link; "Device IP address" lists every address with its link and `ress-gateway.local`. `/api/status` `sys` has new fields `via`, `eth_up`, `eth_ip`, `eth_dhcp`; `sys.ip` and `/api/config` `ip` are the address of the active link. Console `NET` shows the same. MQTT payload unchanged.
- **ress-gateway.local over Ethernet:** the mDNS library of this core only serves the interface key `ETH_DEF`, so the bridge interface key changed from `RESS_ETH` to `ETH_DEF` (the Arduino `ETH` class is not used). The STM32 filter now also passes mDNS (MAC 01:00:5E:00:00:FB, UDP 5353); other multicast stays blocked (PC test).
- **Board test:** (1) Wi-Fi out of reach: NTP syncs and `[MQTT] Connected` within about a minute; the page shows "Data goes out over: Ethernet"; `ETHBR` DNS 192.168.1.1. (2) Wi-Fi and cable: data over Ethernet; pull the cable: `[MQTT] Link changed from Ethernet to Wi-Fi`, connected again within about 30 s. (3) `http://ress-gateway.local` opens from a PC on the cable network, with and without Wi-Fi. (4) STM32 `ERR` clean; `ETHBR` lost 0, bad 0.

**Ethernet-only test result (user, 18 Dec 2026): it worked.** NTP, MQTT and the web page run over the cable alone.

**Stage 4, stored gateway address (built 18 Dec 2026; ESP32 only; builds, PC tests pass, not flashed).** The gateway's own Ethernet address (DHCP or fixed) is now part of `SystemConfig` (`eth_mode`, `eth_ip`, `eth_mask`, `eth_gw`, `eth_dns`): saved in NVS, in the network backup blob (new tags 21 to 25, an old copy without them keeps DHCP) and therefore in the STM32 EEPROM; a replaced ESP32 gets it back (same rules as every other setting, see section on the settings backup). `EthNet::setConfig` checks the boxes (host address, mask like 255.255.255.0, gateway in the same network), stores, bumps the revision, and applies at once when the cable is in; every time the cable comes up the stored choice is applied again. The web page **Ethernet** has a new card "Gateway address (web page and MQTT)" (DHCP or fixed, 4 boxes, endpoint `POST /api/ethesp`); the old form is now called "Logger chip address" (the STM32's own address, ping only). Console: `ETHBR IP <ip> <mask> [gw [dns]]` and `ETHBR DHCP` now also store. A fixed address posts `IP_EVENT_ETH_GOT_IP` itself so mDNS (`ress-gateway.local`) works with it. Recovery from a wrong fixed address: setup Wi-Fi `http://192.168.4.1`, or console `ETHBR DHCP`. Long-run counters: the periodic `[SYS]` line now ends with `eth=<link> fr=<in>/<out> bad fail lost`; for a 1 hour and a 24 hour run these must stay 0 (or rise very slowly) while `fr` keeps rising, with `heap`/`min` flat and no reset.
- **Board test:** (1) Ethernet page: choose "Fixed address", fill 192.168.1.60 / 255.255.255.0 / 192.168.1.1, save; open the new address; power-cycle both boards: the same address comes back. (2) Choose DHCP again: address by DHCP after a few seconds. (3) Bad values (mask 255.0.255.0, gateway in another network) are refused with a message. (4) Swap in an erased ESP32: the address returns from the STM32 backup. (5) `http://ress-gateway.local` still opens with a fixed address.
- **Cleanup (user: do it, 19 Dec 2026):** `w5500_app.c/.h` (a v1 listener on W5500 socket 0, which the raw bridge socket now owns; never called) are deleted and out of `CMakeLists.txt`; `CODE_MAP.md` updated. The test commands stay but are named and sorted as debug: ESP32 `ETHBR PROBE`, `ETHBR DISCOVER`, `ETHBR KEEP`, `ETHBR ON|OFF|RESET`, STM32 `ETH RAW ON|OFF` (turning it off stops the ESP32's Ethernet). They are small and help to find faults at a site.

**Link selector (user decisions 19 Dec 2026: LoRa stays out until phase 6; failover by a real MQTT check; built, ESP32 only, builds, PC tests pass, not flashed).**
- **Rules.** Order is fixed: Ethernet, Wi-Fi, 4G. Ethernet is always on and has no switch. Wi-Fi has a switch (stored since before) and 4G has a switch (new). The first link that is on and usable carries the data. 4G does not carry data yet (phase 5): its switch only starts or stops the module. LoRa is not an IP link and is not in the selector.
- **Failover, automatic, no setting** ([net_link.cpp](../ESP32/src/net_link.cpp), PC test `link`). Ethernet counts as usable when it has an address and the gateway answers (as before). If MQTT then cannot connect for 5 minutes while Wi-Fi is connected, the cable has no internet behind it: `EthNet::holdOff` takes the Ethernet interface down for 10 minutes (then 20, 40, 60 if it fails again; forgotten after 2 minutes of a good MQTT connection over Ethernet), Wi-Fi carries the data, and Ethernet is tried again by itself. Taking the interface down (not only changing the default route) is needed because lwIP sends same-subnet traffic out of the first interface in its list. Without another link nothing is paused. NTP starts again when the link in use changes. Log line `[LINK] MQTT could not connect over Ethernet for 5 min ...`.
- **Setting.** The old four-way `link_mode` list is gone: `link_mode` is now only "0 = 4G off, anything else = on" (the stored values 1, 2, 3 of older copies all count as on; the old "4G first" order and "4G only" are no longer a thing: switch Wi-Fi off for 4G only).
- **Web.** New page **Links** (sidebar): one row per link with its switch, status and an "In use" mark; Ethernet row says "always on" and shows "Paused, no internet through the cable, back in N min" when paused. The Wi-Fi switch moved there from Settings (Settings points to it). The 4G page lost the Link mode card. New endpoint `POST /api/link4g` (`on=0|1`); status `sys` gets `lte_on`, `eth_hold` (seconds), `eth_why` (1 gateway silent, 2 no internet).
- **Console.** `LINKS` shows the three links and which one is in use; `LINKS 4G ON|OFF` switches the module (stored); `WIFI ON|OFF` as before.
- **Board test:** (1) Links page shows Ethernet first, "In use". (2) Switch Wi-Fi off and on: it changes at once, the setup Wi-Fi stays. (3) Switch 4G on: module starts (`LTE`), off: it stops; both survive a restart. (4) Failover: with Wi-Fi connected, give the cable a network without internet (unplug the TP-Link uplink): after about 5 minutes `[LINK] ...` appears, MQTT connects over Wi-Fi, the page shows "Paused" and "In use" on Wi-Fi; plug the uplink back: after the pause Ethernet comes back. (5) Pull the cable: MQTT moves to Wi-Fi within about 30 s as before.

**Not built yet:** 4G carrying data (phase 5), OTA over Ethernet test, LoRa as a link (phase 6).

**Board test for step 1 (flash both boards):**

1. Console `ETH` at boot with no cable: state "no cable", **no new error** in `ERR`.
2. Plug the cable into the router: within about 5 s the state is "connected (DHCP)" with an address. The router shows the device. `ping` works.
3. Unplug: "no cable", address gone. Plug in again: connects by itself.
4. `ETH STATIC <free address> <mask> <gw>`: connects at once with that address. `ETH DHCP` returns to the router.
5. `ETH FALLBACK ...` with the cable in a network **without** DHCP: after about 15 s it uses the fixed address ("DHCP had no answer").
6. Web page (Wi-Fi) menu **Ethernet**: status matches the console; saving a fixed address works; the header chip shows the address.
7. SD logging and the flash queue keep working while Ethernet is busy (watch `ERR` for `E1201`).
8. Measure 3.3 V at the W5500 module.
9. Console `NET` on the STM32 and on the ESP32 shows the same links and addresses. `WIFI OFF` on the ESP32 console (or the Settings switch): the router Wi-Fi drops, the setup Wi-Fi stays, `NET` says OFF, MQTT shows not connected; `WIFI ON` brings it back and the data catches up.

**User feedback after the board test of the link selector (19 Dec 2026), plan waits for OK.** The Links page works. Three issues: (1) `ress-gateway.local` does not open when Wi-Fi is disconnected (over Ethernet). Not found by reading the code: the mDNS library has the `ETH_DEF` interface, IGMP is on, the W5500 socket receives multicast. Added a diagnosis: `ETHBR` now has a line "ress-gateway.local: mDNS questions seen N; interface ETH_DEF found; multicast (IGMP) on". Ask the user to flash the ESP32 (and the STM32 if it still has the old filter, mDNS needs the new one), switch Wi-Fi off, ping `ress-gateway.local` from the PC and send the `ETHBR` text: N = 0 means the questions do not reach the ESP32 (STM32 filter or PC), N above 0 means the ESP32 does not answer (mDNS interface). (2) The user wants to choose the failover order on the Links page and to edit the Ethernet, Wi-Fi and 4G settings from there (edit button). (3) With many gateways on one network `ress-gateway.local` is ambiguous: the user suggests the host name `ress-<boardID>.local` (link gets long) and the setup Wi-Fi name `RESS_<boardID>` instead of `RESS_GATEWAY_AP`. Facts for the plan: the board ID is 14 characters (default `RB261107RFT001`), editable in Settings (saving restarts the ESP32); `DEFAULT_AP_SSID` is used in `gateway_wifi.cpp`, `gateway_status.cpp`, `web_server.cpp` and `TUTORIAL_OTA_MQTT_ID.md`; the mDNS library of IDF 4.4 has one host name only, so `ress-gateway.local` cannot stay as a second name. Open question for the user: may Ethernet move in the order, or only Wi-Fi and 4G?

**Gateway name, setup Wi-Fi name and link order (user decisions 19 Dec 2026: host name `ress-<boardID>.local`, Ethernet fixed on top; built, ESP32 only, builds, PC tests pass, not flashed).** New `device_name.cpp/.h`: from the board ID (set at start-up after the restore; saving a new board ID already restarts the ESP32) it makes the host name `ress-<boardid>` (lower case, letters, digits, `-`) and the setup Wi-Fi name `RESS_<boardid>` (32 characters at most; empty ID: `ress-gateway` and `RESS_GATEWAY_AP`). `ress-gateway.local` is gone (mDNS has one host name per device). mDNS also announces a `_http._tcp` service named after the board ID, so a scanner can list all gateways; the router sees the host name as the Wi-Fi host name. `/api/status` `sys` has `host` (with `.local`) and `ap_ssid`; the Links page, the dashboard address list, the console `NET` and the Settings board-ID label show them. The password of the setup Wi-Fi is unchanged. Link order: Ethernet is always first and cannot move. Wi-Fi and 4G can change places with the arrows on the Links page (`POST /api/linkorder`, `lte_first=0|1`), only while 4G is on (409 "Switch 4G on first"); stored in `link_mode` (1 = Wi-Fi then 4G, 2 = 4G then Wi-Fi), so it is in NVS and in the STM32 backup with no new tag; switching 4G off forgets the order. 4G carries no data yet, so Wi-Fi still carries the data (phase 5 will use the order). Each row has an **Edit** button: it opens the page of that link (Ethernet: `#ethernet`, Wi-Fi: `#settings`, 4G: `#lte`); the forms were not copied into the Links page (a deviation from the plan, which said "under the row"; ask if the user wants them inline). Failover (5 minutes without MQTT, pause 10/20/40/60 minutes) is unchanged and is for Ethernet only.
- **Board test:** (1) flash the ESP32: the setup Wi-Fi is `RESS_<boardID>`; `http://ress-<boardid>.local` opens (Wi-Fi on, then Wi-Fi off over Ethernet; run `ETHBR` and send the "mDNS questions seen" line if it does not). (2) Links page: switch 4G on, the arrows swap Wi-Fi and 4G, survive a restart; with 4G off the arrows are grey. (3) Edit buttons open Ethernet, Settings and 4G. (4) Change the board ID in Settings: after the restart both names follow it. (5) Two gateways with different board IDs on one network: both names open the right one.

**Board result 19 Dec 2026 (user) and a speed-up.** After flashing the ESP32 (and the STM32 with the mDNS filter) the page opened as `ress-rb261110rft001.local`; the `ETHBR` line showed 170 mDNS questions seen and multicast on, so the mDNS path works at frame level (the earlier `ress-gateway.local` failure was most likely the STM32 without the filter; still to confirm with Wi-Fi off). Ethernet first showed "Paused: the router did not answer, back in 54 s" and then came up by itself (ETH 192.168.1.101, data over Ethernet, MQTT connected): the first ARP check to the router got no answer (cause not found; UART lost 0, bad 0). Speed-up built (ESP32 only, builds, PC tests pass, not flashed): the wait for the router's ARP answer is 8 s (was 20 s) and the pause after a silent router is 5, 10, 20, 40, 60 s (was always 60 s); the count is cleared when the router answers. The first answer normally takes milliseconds, so a good link is usable a few seconds after DHCP. If it still fails at the first try, send the `[ETH]` lines and `ETHBR PROBE`.

**Open issue, skipped by the user on 19 Dec 2026: `ress-<boardID>.local` does not resolve when Wi-Fi is not connected.** Over Ethernet only (Wi-Fi in range of nothing), the page opens at `http://192.168.1.101` but `ping ress-rb261110rft001.local` says "could not find host". Ethernet was stable (up 480 s, no failures). `ETHBR` shows mDNS questions arriving (601 in 8 minutes, all mDNS on the network, not only ours), multicast on, interface `ETH_DEF` found, but the ESP32 sent only 8 frames in the same time, so it probably does not answer. With Wi-Fi connected the name works, most likely answered by the Wi-Fi side. Not found. Ideas for later: (1) a counter for mDNS answers actually sent, to see where the answer is lost; (2) join the multicast group 224.0.0.251 on the Ethernet interface by hand each time it comes up (the switch-off and on of the interface may drop the membership; not confirmed, this run had no switching); (3) check the PC (network profile "Private", same router). Use the IP address meanwhile. Also noted: the STM32 chip's own address (192.168.1.100) is only a leftover of the first Ethernet test and could be removed later.

**Web page layout change (user request 19 Dec 2026; built, ESP32 only, builds, PC tests pass, not flashed, not seen in a browser yet).** The sidebar now has only Dashboard, Devices, Analog-Digital, Links, Settings, System. Ethernet, 4G LTE and the new **Wi-Fi** page are sub-pages of Links (routes `#ethernet`, `#lte`, `#wifi` still exist): each row of the Links page has a **Configure** button, the sub-pages have a "< Links" back link and the top bar shows "Links / Ethernet", Links stays lit in the sidebar. The Links table is now: Priority (1 fixed for Ethernet, 2 and 3 with the arrows), Link, Enabled, Status (with "In use"), Configure. New Wi-Fi page: status table (state, network, address, signal, on/off switch), Scan, name and password, one **Save and connect** button. It posts to the new `POST /api/wifisave` (`wifi_ssid`, `wifi_pass`; SSID 1 to 63, password empty or 8 to 63, an empty password keeps the stored one unless the network changes), stores it (NVS, new revision, STM32 backup) and connects again at once with `GatewayWiFi::reconnect()` (no restart). The Settings page lost its Wi-Fi cards and now holds MQTT, time zone and publishing ("Save and reboot" as before), with a pointer to Links.
- **Board test:** (1) sidebar shows six entries, no Ethernet or 4G LTE. (2) Links > Configure opens Ethernet, Wi-Fi and 4G, the back link and the top bar work. (3) Wi-Fi page: scan, select a network, enter the password, Save and connect: status turns Connected within about 10 s without a restart; a wrong password shows Not connected and the old settings are kept in the page only after saving (so re-enter the right one). (4) Settings still saves MQTT and restarts; the Wi-Fi name is unchanged after it. (5) Reload keeps the new Wi-Fi after a power cycle.

**Universal repeater works (user, 19 Dec 2026).** With the TP-Link switched back to universal repeater mode (DHCP server in the Huawei router) the gateway's Ethernet works. This replaces the 18 Dec result "no DHCP answer behind the repeater": that failure came before the STM32 DHCP socket-7 fix, the UART reader task and the later link fixes. Both the repeater and WISP mode are now known to work. Not recorded: the address it got and how long it took.
