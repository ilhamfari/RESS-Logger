# RESS Logger: Product Requirements

15 December 2026

RESS Logger is a data acquisition unit, data logger and IoT gateway, used for Indomaker.

## 1. Overview

It reads power meters, inverters and board inputs, keeps the records on the device and sends them by MQTT. Phases 1 and 2 and the recording system are tested on the board. Phase 3: the analog inputs are tested on the board (15 Dec 2026); the digital inputs are not tested yet. Phases 4 to 7 are not started.

The product must:

- Read Modbus RTU devices on 3 RS485 ports, set up from a web page with reusable device templates.
- Keep recording when the ESP32, Wi-Fi or server is down.
- Store records in flash memory and as CSV files on an SD card.
- Send readings by MQTT and accept relay and inverter commands.

People use it in three ways: the web page for setup, the USB console for service, and MQTT for data and control.

## 2. Hardware (HW v2)

The board has two processors: an STM32F407VGT6 for measurement and storage, and an ESP32-S3-WROOM-2 for the network. Source: schematic "REES Control Only 2", rev 1.0, plus three sheets from "sch_rees_pd_2" (LoRa, EC200, EEPROM).

| Block | On the drawing | Used by firmware |
| --- | --- | --- |
| Power | 24 VDC input, buck to 12 V, linear 5 V and 3.3 V | Yes |
| RS485 | 3 isolated channels (RS485-1, -2, -3) | Yes |
| STM32 to ESP32 | UART (PA2, PA3) and ESP32 reset (PC3) | Yes |
| Flash | W25Q128, 16 MB | Yes |
| EEPROM | 24C256, 32 KB | Yes |
| Clock | DS3231 with backup battery BT1 | Yes |
| SD card | SPI, chip select PA4 | Yes |
| Relays | 2 outputs (PA7, PC0), terminals J19 and J20 | Yes |
| Digital inputs | 2 isolated (PA5, PA6), active low | Yes, not tested |
| Analog inputs | 4 channels on ADS1115, divider x0.3, no shunt | Yes. Works on the board (15 Dec 2026); 4-20 mA not tested |
| Ethernet | W5500 on the STM32 | Chip detection only |
| LTE | EC200EU on a 7-pin header, ESP32 side | No |
| LoRa | RFM95W-915, ESP32 side | No |
| CAN | MCP2515 and SN65HVD230, ESP32 side | No |
| TFT | SPI connectors for both processors | No |
| USB and SWD | Micro-B console and programming header | Yes |

The OLED display of the old design is not used any more.

## 3. System architecture

If the ESP32, Wi-Fi or server is down, the STM32 keeps recording and the waiting records are sent later, oldest first.

```mermaid
flowchart LR
    R["RS485 devices<br/>3 ports, up to 16"] -->|Modbus RTU| S
    I["Board inputs<br/>4 analog, 2 digital"] --> S
    S["STM32F407<br/>reads, keeps time,<br/>records, relays"] <-->|UART| E["ESP32-S3<br/>Wi-Fi, web page,<br/>NTP, OTA, MQTT"]
    S <--> F["Flash queue"]
    F --> D["SD card CSV"]
    E <--> B["MQTT broker"]
```

- The two processors talk over UART at 460800 baud, in frames `$payload*XX`.
- MQTT uses payload contract version 3 with QoS 1, on topics `ress/{BoardID}/telemetry`, `/status`, `/cmd` and `/cmd/ack`.
- The ESP32 keeps the Modbus setup, input setup and device templates. The STM32 keeps its own copy of the setup in EEPROM.
- Ethernet (W5500) is on the STM32. It passes raw Ethernet frames to the ESP32, which gets its own Ethernet interface (own MAC and IP); the web page and MQTT then work over Ethernet with one web server and one MQTT client. The STM32 keeps recording without the ESP32.
- The STM32 EEPROM also holds a backup of everything else the user sets on the ESP32 (Wi-Fi, broker, board ID, topics, interval, time zone, 4G, and the names and units of devices, points and inputs). A replaced ESP32 takes it all back; it never overwrites it with defaults.

## 4. Requirements

Every requirement is a must unless it is marked (should) or (could). These priorities and the acceptance tests are proposals. "Built" means the code exists; section 6 shows what is checked on the board.

### Data acquisition

| ID | Requirement | Accepted when | Build |
| --- | --- | --- | --- |
| A1 | Read Modbus RTU on 3 RS485 ports, each with its own baud rate and format | A real device is read on each port | Built |
| A2 | Up to 16 devices and 256 values, at most 64 per device | A full setup loads and logs correctly | Built |
| A3 | Convert integer, float, bit and text data with scale, offset and calculations | Values match the device display | Built |
| A4 | Set up devices on the web page, with templates that can be downloaded and uploaded | A new device is logged with no new firmware | Built |
| A5 | Read 4 analog inputs as 0-10 V | Matches a multimeter at 0, 5 and 10 V | Built. Board: works (15 Dec 2026) |
| A6 | Read analog inputs as 4-20 mA with an external shunt (should) | Correct value; error when the wire is removed | Built, not tested (no shunt yet) |
| A7 | Read 2 digital inputs as on/off or pulse counter, up to 25 pulses per second | Total is correct and stays after power off | Built, not tested on the board |
| A8 | Read the 3 RS485 ports at the same time (should) | A slow port does not delay the others | Not built |
| A9 | Read CAN devices (could) | To be defined | Not built |
| A10 | Read Modbus TCP devices over Ethernet (should) | A TCP device is read and logged | Not built |

### Data logger

| ID | Requirement | Accepted when | Build |
| --- | --- | --- | --- |
| L1 | Record every 1 to 60 minutes, stamped at second 00 | Times fall on the interval | Built |
| L2 | Keep recording without the ESP32 or network, using the battery clock | Time and records are correct after a restart with no network | Built |
| L3 | Keep records in flash until sent, safe against power cuts | No record is lost when power is cut | Built |
| L4 | Write one CSV file per device per day, with the time zone in the header | Files open and show the correct local time | Built |
| L5 | Copy stored records to a newly inserted SD card without stopping logging (should) | All records in flash appear on the card | Built |

### IoT gateway

| ID | Requirement | Accepted when | Build |
| --- | --- | --- | --- |
| G1 | Send records by MQTT, oldest first, until confirmed; leave out invalid values | The server gets every record after an outage | Built |
| G2 | Switch 2 relays from web page, MQTT and USB; restore them after restart | The relay changes and the server gets a reply | Built |
| G3 | Turn the GoodWe inverter off, on and restart from MQTT | The inverter changes state and a reply is sent | Built |
| G4 | Up to 10 commands per board, relays and Modbus writes (should) | 10 commands can be set up and run | Not built |
| G5 | Selectable link: Wi-Fi, LTE, LoRa, pairs with failover, or Ethernet (should) | Data still arrives when the first link is off | Partly: data over Wi-Fi only. The 4G module, its signal reading, link mode and APN settings are built (not board tested). Ethernet step 1 (connect by itself, DHCP and fixed address, status page) is built (PC tests only) |
| G6 | Ethernet connects by itself when a cable is plugged in, with DHCP and an optional fixed address, and carries the web page and MQTT | Plug the cable: address in about 5 s; open the web page and see MQTT data over Ethernet with Wi-Fi off | Step 1 works on the board. The web page and MQTT over Ethernet (a frame bridge to the ESP32, four stages): stage 1 passed on the board, stage 2 built and PC-tested (not flashed), stages 3 and 4 not built |

### Setup, display and maintenance

| ID | Requirement | Accepted when | Build |
| --- | --- | --- | --- |
| M1 | Web page for devices, network, time zone and system settings | Settings are kept after restart | Built |
| M2 | Update ESP32 firmware by web upload or MQTT command (should) | Update works; the remote path refuses an older version | Built |
| M3 | Restart the ESP32 automatically when it stops answering | Gateway recovers with no manual action | Built |
| M4 | Report errors as codes on the USB console | A removed part shows its code | Built |
| M5 | Show status and errors on a TFT display (should) | To be defined with the display model | Not built |
| M6 | Protect the web page with a login (could) | Settings cannot be changed without a password | Not built |
| M8 | Show which links are up and their addresses (console `NET`, dashboard card) and let the user switch the router Wi-Fi off (the setup Wi-Fi stays on) | `NET` matches what the router and the page show; `WIFI OFF` drops only the router link | Built (PC tests only) |
| M7 | Keep every user setting in the STM32 EEPROM, so a replaced or erased ESP32 gets them back | Swap the ESP32: all settings, devices, names and relay states are as before | Built. PC test passes (18 Dec 2026, see HANDOVER); not tested on the board |

### Rules that always apply

- The MQTT message format does not change.
- Empty values are never sent; an invalid value is left out.
- Stored records and MQTT times are UTC. CSV files and screens show local time (default GMT+7).
- Nothing is recorded until the clock has a valid time.
- A firmware update keeps the user's setup.
- A new or erased ESP32 must never overwrite the setup or settings kept in the STM32 (found 18 Dec 2026: a replaced ESP32 sent its defaults and replaced the user's setup).
- The design fits the memory of the STM32, ESP32, EEPROM and flash, and the web page stays light.

## 5. Phase plan

No dates are set for the remaining phases.

| Phase | Content | State | Needs |
| --- | --- | --- | --- |
| 1 | Board support: pin map, shared SPI bus, 2 relays, error codes | Tested on board | |
| 2 | Modbus on 3 RS485 ports, data type conversion | Tested on board; real meter on port 2 only | |
| Added after 2 | Recording, ESP32 watchdog, 16 devices, templates, time zone | Partly tested | See sections 6 and 7 |
| 3 | Board inputs: 4 analog (0-10 V, 4-20 mA), 2 digital (on/off, counter) | Analog 0-10 V tested on the board; digital and 4-20 mA not tested | Digital board test, shunt |
| 4 | TFT display: status and errors on the ESP32. Done last, after phase 7 | Not started | Display model |
| 5 | 4G/LTE (EC200), switching to and from Wi-Fi. LTE can be the main link or the failover. APN auto by default, manual possible. Signal shown on the web page | Plan agreed. Step 1 (power-on and console `LTE` command) works on the board (15 Dec): SIM ready, Telkomsel LTE band 40, 3 of 4 bars. Power off and power on (by cutting the PWR enable) work on the board (15 Dec). Step 2 (4G LTE web page with signal, link mode and APN settings, background module control) built, not tested on the board. Wiring checked: ESP32 boots with the module, UART is 3.3 V | Telkomsel SIM |
| 6 | LoRa and CAN | Not started | What each one talks to |
| 7 | Ethernet, Modbus TCP, MQTT on the STM32, full test, OTA test | Not started | Test network |

Not in any phase yet: up to 10 commands (G4), reading the RS485 ports at the same time (A8), error codes over MQTT, and web page login (M6).

## 6. Checked so far

| What was checked on the board | Result seen | Date |
| --- | --- | --- |
| Template download, upload, load and delete | Reported to work correctly | 14 Dec |
| Recording by the STM32, one CSV row per device, flash queue, `SDCOPY ALL` | Reported to work | 13 Dec |
| ESP32 watchdog and error status | Reported to work | 13 Dec |
| Boot check of clock, EEPROM, flash, SD, ADS1115, Ethernet chip | No active errors. This shows the chips answer, not that they measure or communicate | 13 Dec |
| Real power meter on RS485-2 | Read after swapping the TX and RX wires | 12 Dec |
| Relays from the web page | Relay triggers | 12 Dec |
| Modbus self-test (`MBTEST`) | Pass | 12 Dec |

**PC tests** (no board) passed on 14 December: clock and time zone, inputs, flash queue with power cuts, STM32 to ESP32 transfer, and the web page. A PC test does not count as a board check.

## 7. Not checked: left for tomorrow

None of these has a board result yet. Flash both boards together first, because an old STM32 does not accept an input setup.

### Phase 3 inputs

- [x] AI1 to AI4 work on the board (reported by the user, 15 Dec 2026; the exact voltages were not written down)
- [ ] Both digital inputs read "not active" with nothing connected, then "active" with a signal
- [ ] Pulse counter: send a known number of pulses, then check the total after power off, with and without BT1
- [ ] Input records appear on the SD card, in MQTT and on the dashboard

### Earlier features

- [ ] RS485-1 and RS485-3 read a real device (check TX and RX wiring)
- [ ] A setup with many devices, up to 16, saves, survives a restart and records
- [ ] With the ESP32 off, recording continues with correct time
- [ ] A changed time zone shows in the CSV, console and web page

### Network and commands

- [ ] After a Wi-Fi or server outage, every waiting record reaches the server in order
- [ ] Relay commands from MQTT get a reply, and the state returns after restart
- [ ] Inverter off, on and restart from MQTT, with the GoodWe connected
- [ ] ESP32 firmware update by web upload and by the `fwupdate` command

### Ethernet step 1 (new, 18 Dec 2026)

Flash both boards first. Details in `HANDOVER.md` section 11.

- [ ] With no cable: `ETH` shows "no cable" and `ERR` shows no new error
- [x] Cable into the router: connected with a DHCP address (192.168.100.90, 18 Dec 2026, user). Router list and ping were not reported
- [ ] Unplug and plug in again: connects by itself, no restart
- [ ] `ETH STATIC ...` and `ETH DHCP` switch at once
- [ ] A network without DHCP and a fixed address set: the fixed address is used after about 15 s
- [ ] The web page menu Ethernet shows the same state and saves a fixed address; the header shows `ETH <ip>`
- [ ] SD logging and the record queue are not disturbed; no `E1201` (SPI conflict)
- [ ] 3.3 V measured at the W5500 module
- [ ] `NET` on the STM32 and the ESP32 console list the same links and addresses; the dashboard card matches
- [ ] `WIFI OFF` (console or Settings): router Wi-Fi drops, setup Wi-Fi stays, data waits; `WIFI ON` reconnects and the data catches up (the supply path in the schematic was not traced)

### Ethernet bridge stage 1 (new, 18 Dec 2026)

- [x] `ETH` shows "Raw frames: socket open" with the cable in; the counts rise (ARP, broadcast) (user, 18 Dec: 149 frames, 39447 bytes, broadcast 42, multicast 107, ARP 13, IPv4 127, IPv6 9, damaged 0)
- [x] Ping the STM32 from a PC: "for this STM32" rises (user, 18 Dec: ping works)
- [x] "most waiting in the chip" stays far below 8192 and "nearly full" stays 0 (user, 18 Dec: 419 of 8192, nearly full 0)
- [ ] No restart, no new error in `ERR`, SD logging unchanged; unplug shows "closed (no link)"

### Ethernet bridge stage 2 (new, 18 Dec 2026; flash both boards)

- [ ] STM32 `ETH`: "Bridge to the ESP32: active" with the ESP32's MAC; "UART bytes lost" stays 0
- [ ] ESP32 `ETHBR`: "from the cable" rises (ARP, broadcast); "bad" stays 0
- [x] STM32 to ESP32 frames work (user, 18 Dec: 64 frames passed, 0 lost, 0 bad)
- [x] ESP32 to cable and back: `ETHBR PROBE <PC ip>` answered in 50 ms (user, 18 Dec). The router ignores the ARP probe (normal)
- [ ] ESP32 `ETHBR DHCP` and `ETHBR DHCP B`: the router's offer comes back
- [ ] Web page, MQTT, records and heartbeat unchanged; no STM32 restart (`ERR`)
- [ ] `ETHBR OFF`: after 35 s the STM32 stops passing frames; `ETHBR ON` brings it back

### Ethernet bridge stage 3 (new, 18 Dec 2026; flash the ESP32; real router or switch, not a repeater)

- [x] Cable in: `ETHBR` shows an IP address by DHCP (user, 18 Dec: 192.168.1.101 from the TP-Link in WISP mode, after the STM32 socket-7 fix; gateway answers)
- [x] Ping the ESP32's Ethernet address from the PC (user, 18 Dec: fixed address 192.168.100.200, 4 of 4)
- [ ] MQTT and DNS over Ethernet (user, 18 Dec: DNS fails while Ethernet is up; Wi-Fi works. Cause: UART frames are read only in `loop()`, which MQTT blocks. Fix built 18 Dec, not flashed: UART reader task. Check: MQTT connects with the cable in, no "no cable" flaps, `ETHBR` "lost" stays 0)
- [x] The web page opens on the Ethernet address (user, 18 Dec: `http://192.168.1.101`, data fills in, after the UART reader task)
- [ ] Ethernet only (no Wi-Fi): NTP syncs, MQTT connects, page shows "Data goes out over: Ethernet", `ETHBR` DNS not 0.0.0.0 (built 18 Dec, not flashed)
- [ ] Wi-Fi and cable: data over Ethernet; cable out: MQTT back over Wi-Fi within about 30 s
- [ ] The page shows the ESP32 Ethernet address (192.168.1.101); the STM32 chip address only as "logger chip"
- [x] Ethernet only (no Wi-Fi): NTP, MQTT and the web page work (user, 18 Dec)
- [ ] `http://ress-gateway.local` opens over Ethernet (STM32 passes mDNS; flash both)
- [ ] Gateway address stored: Ethernet page, "Gateway address", fixed address saved, same after power cycle; DHCP again; bad values refused (built 18 Dec, ESP32 only, not flashed)
- [ ] Swap in an erased ESP32: the stored Ethernet address comes back from the STM32 backup
- [ ] 1 hour and 24 hour run over Ethernet: `[SYS]` counters `bad`, `fail`, `lost` stay 0, heap flat, no reset (built 18 Dec: counters in the `[SYS]` line)

### Link selector (user decided 19 Dec 2026; built, ESP32 only, not flashed)

- [ ] Links page: Ethernet first and "always on", Wi-Fi and 4G have a switch each, "In use" on the link carrying the data (LoRa stays out until phase 6)
- [ ] Wi-Fi and 4G switches work at once and survive a restart (4G: the module starts and stops, `LTE`)
- [ ] Failover: cable without internet and Wi-Fi connected: after about 5 minutes Ethernet is paused, MQTT connects over Wi-Fi, the page shows "Paused" (then back on Ethernet by itself)
- [ ] The old four-way "Link mode" list is gone from the 4G page; Settings points to the Links page
- [ ] Cleanup: the build still works without `w5500_app.c` (STM32 builds; PC test passes; flash the STM32 only if you want the new `ETH RAW` help text)
- [ ] Unplug and plug in: the interface goes down and comes back; Wi-Fi and the rest unchanged
- [ ] 19 Dec user feedback, open: `ress-gateway.local` over Ethernet with Wi-Fi off (diagnosis line added to `ETHBR`, flash and report)
- [ ] Host name `ress-<boardID>.local` opens (Wi-Fi on; and over Ethernet with Wi-Fi off); the setup Wi-Fi is `RESS_<boardID>`; both follow a new board ID after the restart (built 19 Dec, ESP32 only, not flashed)
- [ ] Links page: arrows swap Wi-Fi and 4G while 4G is on (grey while off), the order survives a restart; Ethernet stays on top; Edit buttons open Ethernet, Settings and 4G
- [x] Ethernet behind a TP-Link in universal repeater mode, DHCP from the Huawei router: works (user, 19 Dec)
- [ ] Two gateways with different board IDs on one network: each name opens its own gateway
- [ ] Web layout: sidebar without Ethernet and 4G LTE; Links > Configure opens Ethernet, Wi-Fi, 4G with a back link (built 19 Dec, not seen in a browser)
- [ ] Wi-Fi page: scan, SSID and password, Save and connect works without a restart; Settings has no Wi-Fi form
- [ ] Ethernet comes up within about 15 s of power-on (router wait 8 s, pause 5/10/20/40/60 s); log `[ETH] ... switched off for N s`
- [x] `ress-<boardID>.local` opens over Wi-Fi + Ethernet (user, 19 Dec)
- [ ] `ress-<boardID>.local` over Ethernet with Wi-Fi not connected: FAILS on the board (19 Dec); skipped for now, see HANDOVER; use the IP address

### Replaced ESP32 (18 Dec 2026: user reported it works; the single steps were not written down)

Flash both boards first. Do this on a board whose settings you have written down.

- [ ] Set Wi-Fi, broker, board ID, interval, time zone and a few devices with names and units on the web page; save; power off
- [ ] Swap in a new (or erased) ESP32 and flash it. After power-on the web page shows every setting, device, point name and unit as before, and the relays keep their state
- [ ] The STM32 console shows no "no stored Modbus setup" after the swap, and the setup revision is unchanged
- [ ] Power the ESP32 a few seconds before the STM32 (or with the STM32 reset button held): the ESP32 waits, sends nothing, and restores when the STM32 answers
- [ ] An existing board flashed with the new firmware keeps all its settings (nothing reset)

### Needs something else first

- [ ] 4-20 mA reading and broken-wire error: fit the shunt first (250 ohm, 0.1 %, from the input terminal to GND)
- [ ] Power cut during recording on the real board: passed on PC only
- [ ] 7-day run with no manual reset: the earlier overnight ESP32 stop has no proven cause

## 8. Known issues, risks and open questions

### Settings backup in the STM32 EEPROM

| Issue | State | Action |
| --- | --- | --- |
| Wi-Fi, broker and 4G passwords are stored as plain text in the EEPROM backup (as they are in the ESP32 NVS) | By design for now | Decide on encryption together with the web page login (M6) |
| An input that is switched off is not stored in the STM32, so a restore brings it back with factory values (its name and unit do come back) | Known limit | None needed |
| A replacement ESP32 that was used before and has a higher settings or setup revision than the STM32 would win | Cannot be told apart | Use a new ESP32, or erase its flash first |
| The STM32 restarted a few seconds after the Ethernet cable was plugged in and the USB console disconnected (18 Dec) | **Fixed.** The DHCP library's address check blocked longer than the 0.5 s watchdog; it is now switched off. Board: connected by DHCP with no restart (18 Dec) | Keep the `[BOOT   ]` restart lines; watch for other restarts |
| The W5500 Mini module supply (`3V3_ETH`) was not traced in the schematic | Found 18 Dec | Measure 3.3 V at the module in the first board test |
| W5500 reset is on PC5 and the ESP32 reset on PC3 (checked in the schematic 18 Dec) | Confirmed by the user | Keep it in mind: never reset the W5500 with PC3 |
| After a fixed-address fallback the router is asked again only after a cable flap or a changed setting | Known limit of step 1 | Add a slow retry if it matters |
| An old STM32 firmware has no backup: with the new ESP32 the setup is sent only after a save on the web page | Known | Flash both boards together |

### Hardware

| Issue | State | Action |
| --- | --- | --- |
| RS485 module TX and RX are crossed | Confirmed on port 2 | Check ports 1 and 3; fix all three in the next PCB |
| The OLED is not used any more, but its old code still drives ESP32 GPIO8 and GPIO9, which the schematic gives to LoRa (DIO0, NSS) | Found by comparing code and drawing | Remove the OLED code before phase 6 |
| No shunt on the analog inputs | By design of this board | Fit an external resistor for 4-20 mA |
| ESP32 EN has no pull-up; BOOT0 can float | From the drawing, not confirmed | Check on the board |
| The "3.3 V" rail calculates to 3.5 V | From the drawing, not measured | Measure it |
| Regulators may run hot with LTE | From the drawing | Check in phase 5. The module accepts 5-12 V, so it can be fed from 12 V if the 5 V regulator is too hot |
| EC200 PWR and RESET are on ESP32 strapping pins GPIO45 and GPIO46 | Board check 15 Dec: ESP32 boots with the module plugged in and after reset. Breakout UART is 3.3 V | Also try a cold power-up in phase 5 |
| EC200 breakout PWR pin is a power-enable level pulled up to about 4.8 V; it goes directly to ESP32 GPIO45 (not 5 V tolerant) | Measured 15 Dec. Firmware now drives the pin (3.3 V high) | J14 pins 6 (RST) and 7 (SLEEP) read 0 V: no problem there. Next PCB: add a series resistor on the PWR line |
| The old buzzer pin (GPIO15) is the EC200 TX pin | Found by comparing code and drawing | Remove the buzzer code in phase 5 |
| RS485 direction pins are not driven | Firmware expects auto-direction modules | Confirm the module type |

### Product

- The web page has no login, MQTT is not encrypted and default passwords are in the firmware. Fix before field installation.
- A broken 0-10 V wire reads about 0 V and cannot be detected.
- Pulses are lost while the logger is off or restarting.
- The firmware version is still 0.1.0; raise it before an OTA release.

### Open questions

1. What does Indomaker need, and by when?
2. Who in the team owns each phase?
3. What accuracy do the analog inputs need?
4. Which TFT display will be used? (SIM: Telkomsel first, APN auto by default, decided 15 Dec.)
5. What do LoRa and CAN connect to?
6. Should error codes go over MQTT? This adds a new key to the message.
