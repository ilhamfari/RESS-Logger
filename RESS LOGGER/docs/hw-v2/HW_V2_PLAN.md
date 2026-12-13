# RESS Controller HW v2 - firmware plan

Status: **planning only. No source file has been changed.**
Source of truth for the hardware: `REES Control Only 2.pdf` (KiCad 10.0.7, rev 1.0).
Flowcharts (editable in draw.io / diagrams.net): [hw-v2-flowcharts.drawio](hw-v2-flowcharts.drawio) - 11 pages.
Feature requirements (connectivity modes, sources, logging, FIFO, commands, memory budgets): [FEATURE_SPEC.md](FEATURE_SPEC.md). Where the two documents differ, FEATURE_SPEC.md is newer.

Pins below were read from the PDF. **Verify them in KiCad before coding**; items marked (verify) were hard to read.

---

## 1. What changed in the hardware

| Area | Old board (current firmware) | New board |
|---|---|---|
| Modbus | 1 channel, USART1, auto-direction | **3 isolated channels** USART3 / USART1 / USART6, each with a DE/RE pin |
| ESP32 link | USART3 (PD8/PD9) | **USART2 (PA2/PA3)** + ESP32_RST on PC3 |
| SD card | SPI | SPI on PB3/4/5, CS **PA4** (SDIO pins are not routed) |
| SPI buses | SPI1, SPI2, SPI3 separate | **one bus**: SD, W25Q128, W5500 and optional TFT share it |
| Flash | W25Q16 (2 MB) | **W25Q128** (16 MB), CS PA15 |
| W5500 | CS PA4, RST PC1 | CS **PB12**, INT PC4, RST PC5 |
| Relays | 4 (PE7..PE10) | **2** (OUT_0 = PA7, OUT_1 = PC0), driven through opto + NPN |
| Digital inputs | none | **2 isolated DI** (IN_0 = PA5, IN_1 = PA6), opto output is active-LOW |
| ADS1115 | 2x 0-10 V + 2x 4-20 mA, ALERT on PE0 | **4x 0-10 V** (175k/75k divider + TLV9004 buffer), ALERT on **PA1** |
| ESP32 | module on its own, no radios | **EC200EU (LTE), RFM95W (LoRa), MCP2515 (CAN)**, TFT connector |
| Display | none | TFT SPI connector on **both** MCUs (J1 = STM32, J6 = ESP32) |

### STM32F407 pin map (new)

| Function | Pins |
|---|---|
| RS485-1 / -2 / -3 UART | PD8,PD9 (USART3) / PA9,PA10 (USART1) / PC6,PC7 (USART6) |
| RS485-1 / -2 / -3 DE+RE | PD1 / PD0 / PE10 |
| ESP32 link | PA2 (TX), PA3 (RX), reset PC3 |
| I2C1 | PB6 SCL, PB7 SDA - DS3231 0x68, 24C256 0x50-0x57 (jumpers J7/J8/J9 for A0/A1/A2, J10 for WP), ADS1115 0x48 |
| RTC reset / ADS alert | PC13 / PA1 |
| SPI | PB3 SCK, PB4 MISO, PB5 MOSI (instance SPI1 *or* SPI3, both map to these pins) |
| SPI chip selects | SD PA4, flash PA15, W5500 PB12, TFT PB8 (DC PB9, RST PB10) |
| W5500 | INT PC4, RST PC5 |
| DI / relays | PA5, PA6 / PA7, PC0 (PC1, PC2 spare) |
| USB FS, SWD, LSE, HSE | PA11/PA12 (micro-B J4), PA13/PA14, PC14/PC15 (32.768 kHz), PH0/PH1 (8 MHz) |

### ESP32-S3 pin map (verify)

UART to STM32: GPIO17 TX / GPIO18 RX. EC200: UART GPIO15/16, PWRKEY 45, RESET 46, SLEEP 47.
Shared SPI: MOSI 11, SCK 12, MISO 13. LoRa NSS 9, DIO0 8, RST 10. CAN CS 6, INT 7. TFT CS 38, DC 14, RST 5. Console UART0 GPIO43/44.

---

## 2. Schematic review findings

Design basis: **`REES Control Only 2.pdf` (KiCad 10.0.7) is the current design.** Its LoRa, EC200 and EEPROM sheets are blank only because of missing libraries, so those three sheets are taken from `sch_rees_pd_2.pdf` (10.0.6). That second file is otherwise an older/different revision (no USB, extra series resistors in the PSU), so none of its other differences are used.

Everything below is read from PDFs only: please confirm in KiCad / on the PCB. Ordered by how much they can block bring-up.

**Likely to stop the board from working**

1. **No pull-ups on I2C1.** SDA/SCL (PB6/PB7) go to the DS3231, 24C256 and ADS1115, and none of the sheets has pull-up resistors (the only 10 k on the ADS sheet is for ALERT). The STM32 internal pull-ups (about 40 k) are too weak for 100 kHz. The old firmware note "I2C1 is dead on this board" points to the same problem. Add 4.7 k to 3V3 on both lines.
2. **ESP32 EN has no pull-up or RC.** Pin EN goes only to PC3 and the PRG header. While the STM32 is in reset PC3 floats, so EN floats (the module datasheet says not to leave it floating). Add 10 k to 3V3 and 1 uF to GND.
3. **BOOT0 jumper.** The 3-pin header labelled `A0_C256` on the STM32 sheet (a leftover name) is the BOOT0 selector, and BOOT0 only has R4 10 k to its middle pin. With no jumper fitted BOOT0 floats. Add a fixed 10 k pull-down and fix the label.

**Will produce wrong values or marginal behaviour**

4. **3.3 V rail is 3.5 V.** U8 (MIC29302 adjustable, Vref 1.24 V) with R19 2.2 k / R20 1.2 k gives about 3.51 V, not 3.3 V. That is close to the 3.6 V limit of the STM32, ESP32 and W5500. Use 2.0 k / 1.2 k (3.31 V) or 2.2 k / 1.3 k (3.34 V). The 5 V divider (2.2 k / 720 R) is fine at about 5.03 V.
5. **RS485 modules.** The module symbols only have VIN/TX/RX/GND, so DE/RE (PD0, PD1, PE10) go nowhere inside the sheets. If the modules are auto-direction, firmware must not depend on DE/RE. Also confirm the TX/RX pin names on the module match the direction (MCU TX -> DI_ISO -> module pin "TX"). **Confirmed wrong on the first board (RS485-2): the module labels are from the module's side, so MCU TX must go to module RX and MCU RX to module TX.** Check RS485-1 and -3 and fix all three in the next PCB revision.
6. **EC200 is only a 7-pin header (J14).** Check that your EC200 board takes 3.3 V UART levels (the chip itself is 1.8 V), that GPIO15 is really ESP TX (goes to module RX), and the PWRKEY polarity. GPIO45 (PWRKEY) and GPIO46 (RESET) are ESP32 strapping pins.
7. **Chip selects have no pull-ups** (SD, flash, W5500, TFT share one SPI bus). Firmware must drive all CS high first thing after reset.
8. **EEPROM address** is set by jumpers J7/J8/J9 (0x50-0x57). The existing code assumes 0x57 (all high). Decide the jumper setting and note it here. J10 is the write-protect jumper (its label says A3).
9. **ADS1115 clamp diodes D2-D5** are drawn with the anode at the signal. A clamp must have its cathode at the signal; as drawn it would hold every input near 0.7 V. Check the symbol in KiCad (details in FEATURE_SPEC.md section 4.3).
10. **5 V LDO heat.** 12 V -> 5 V and 12 V -> 3.3 V are linear. With EC200 bursts of up to 2 A the 5 V LDO can dissipate over 10 W.

**Minor**

- The ADS1115 sheet is titled "12 bit"; the chip is 16-bit. Input scaling is 0-10 V -> 0-3.0 V (175 k / 75 k), so use the +-4.096 V range.
- LoRa is the RFM95W-**915** variant (902-928 MHz). That covers the Indonesian 917-923 MHz band, but set the frequency plan in firmware. DIO1-DIO5 are not connected, only DIO0 is.
- ESP32-S3-WROOM-2 has octal flash; `platformio.ini` is still set for WROOM-1 (`qio_opi`).
- ESP32 3.3 V has only one 4.7 uF capacitor near the module.
- The TFT connector has no backlight or touch pins, so it is display only.

---

## 3. Feature coexistence

**Run together (no conflict with the planned design)**
- 3x Modbus + ADS1115 + 2 DI + 2 relays + RTC + EEPROM + SD logging + ESP link + USB console.
- ESP32 side: MQTT, web server, OTA, NTP, LoRa and CAN.

**Must be selected or arbitrated**

| Topic | Choice / rule | Recommendation |
|---|---|---|
| Uplink | Seven selectable modes (Wi-Fi, GSM, LoRa, three pairs, Ethernet) | One active link at a time; pair modes are ordered failover. Keep EC200 powered down while it is not the active link |
| Ethernet | W5500 is on the STM32, MQTT is on the ESP32 | Now a required mode (link_mode 7): MQTT client runs on the STM32. Planned as the last phase (see FEATURE_SPEC.md) |
| STM32 SPI bus | SD, flash, W5500, TFT take turns | Bus lock with per-device clock settings. TFT on this bus would compete with SD logging |
| ESP SPI bus | LoRa, CAN, TFT take turns | Fine at these data rates, use the same lock idea |
| TFT location | STM32 or ESP32 | **ESP32.** The ESP has PSRAM (a 320x240x16 frame is 150 KB, the whole STM32 has 192 KB), and the STM32 SPI bus is already shared by logging. The STM32 connector stays wired for later |
| LoRa role | Uplink mode 3, 5, 6 | Compact frames to a LoRa gateway (see FEATURE_SPEC.md); the gateway is outside this board |
| CAN role | Not decided | Needs a role (which device, which frames). Planned as an ESP32-sourced device block until you decide |
| Modbus engine | Blocking (today) vs non-blocking | **Non-blocking, one state machine per channel** (page 4). Blocking would run the 3 channels one after another |
| RTOS | Bare-metal loop vs FreeRTOS | Keep bare-metal cooperative loop (smaller change, fits in memory). Revisit only if TFT stays on the STM32 |

---

## 4. Error reporting (no hidden fallback code)

Rule: every component is probed or checked; on failure the code calls `Health_Report(component, reason)` and carries on. The component's driver then returns "not ready". There is **no alternate path** (for example "no RTC, use NTP only") beyond what is already a normal feature.

Code format `E<CC><RR>` (component, reason). Initial table:

| Component | CC | Reasons (RR) |
|---|---|---|
| RTC DS3231 | 01 | 01 no ACK, 02 oscillator-stop / invalid time, 03 write failed |
| EEPROM 24C256 | 02 | 01 no ACK, 02 config CRC bad, 03 write verify failed |
| Flash W25Q128 | 03 | 01 JEDEC ID mismatch, 02 erase/write timeout |
| SD card | 04 | 01 no card, 02 mount failed, 03 write failed |
| ADS1115 | 05 | 01 no ACK, 02 conversion timeout, 03 config readback mismatch |
| W5500 | 06 | 01 not found, 02 link down |
| Modbus ch1 / ch2 / ch3 | 07 / 08 / 09 | 01 timeout, 02 CRC, 03 exception, 04 offline |
| ESP32 link | 10 | 01 no answer, 02 frame checksum errors |
| DI / relay | 11 | 01 relay readback mismatch |
| ESP32 side (Wi-Fi, LTE, LoRa, CAN, MQTT, TFT, NTP, OTA) | 20-27 | defined when each module is added |

Where it is shown: console command `ERR` / `HEALTH`, SD log, last error in EEPROM, `$STAT,ERR,...` frame to the ESP32, status LED, TFT.
**Decision for you:** publishing the active codes over MQTT would be a new key in the `gw` block. The payload contract stays unchanged until you approve that.

---

## 5. Memory budget

### STM32F407VG (1 MB flash, 128 KB SRAM + 64 KB CCM, CCM is not DMA-capable)

Measured from the current build (`build/Debug/RESS_LOGGER.elf`):

| | Now | Notes |
|---|---|---|
| Flash | 129.6 KB of 1024 KB (12.7 %) | not a constraint |
| RAM (.data + .bss) | 48.1 KB of 128 KB (37 %) | 64 KB CCM completely unused |
| Biggest RAM users | runtime tables 8.1 KB, snapshot 7.8 KB, replay snapshot 7.8 KB, record buffer 7.4 KB, staging 3.6 KB | USB CDC buffers 4 KB |

Estimate for HW v2 (2 -> 3 configured devices scales those tables by about 1.5x):

| Item | Estimate |
|---|---|
| Modbus engine, 3 channels + tables | about 12 KB (was 8 KB) |
| Snapshot + replay + record + staging | about 41 KB (was 27 KB) |
| ADS1115, DI, health ring | about 2 KB |
| **Total .bss** | **about 66 KB (51 % of SRAM)** |

Rules:
- Put CPU-only tables (runtime, staging, replay snapshot, record buffer) in **CCM** -> main SRAM drops to about 40 KB. Anything touched by DMA stays in SRAM. Check that the SD/SPI driver does not DMA from the record buffer.
- Linker `_Min_Stack_Size` is only 1 KB today. Set a real stack (4 KB suggested) and add a stack-watermark check.
- A full-screen frame buffer does not fit on the STM32. TFT on the STM32 would need two partial buffers (about 13 KB each) with DMA.
- Flash headroom is large, but keep one 128 KB sector free for settings.

### ESP32-S3 (WROOM-2: octal flash and PSRAM, 16 MB flash layout today)

| Item | Rule |
|---|---|
| Internal RAM (about 300 KB free after Wi-Fi) | Wi-Fi, lwIP, SPI DMA buffers, task stacks |
| PSRAM | 16 KB JSON buffer, 16 KB MQTT buffer, display sprites, LoRa/CAN logs - use `ps_malloc`, never large static arrays |
| Flash | `default_16MB.csv` gives two app slots of about 6.5 MB each: enough for OTA |
| Stacks | loopTask 16 KB (set today). Add small dedicated tasks for EC200 AT parsing and the display, 4 KB each |
| New code | LTE uplink (PPP) about 40-60 KB RAM when active; LoRa and CAN under 4 KB each |

---

## 6. Work phases (each phase builds and is testable on its own)

0. **Branch + bring-up checklist.** Create the HW v2 branch; test each board function with a throwaway sketch / console command. No product code.
1. **Board support.** New pin map in CubeMX/`.ioc`, clocks, USART2/3/1/6, one SPI bus lock, SD on the new CS. Add the health/error module and the `ERR` console command.
2. **Modbus x3.** Replace the single global Modbus engine with an instance per channel (non-blocking). Keep the configurable point table (`configurable_modbus.c`). Extend the config frames to carry the channel.
3. **ADS1115, DI, 2 relays.** New ADS config (4x single-ended 0-10 V, ALERT on PA1), DI debounce, relay count 2. Update the relay contract (relay1/relay2) and relay persistence for the 16 MB flash.
4. **ESP bridge update.** New frames for ADS/DI/health, channel field in the Modbus config frames. TFT on the ESP32.
5. **LTE uplink.** EC200 power control, PPP, uplink manager with Wi-Fi/LTE failover, network time.
6. **LoRa and CAN.** After you decide their roles.
7. **Ethernet (optional), regression, OTA test.**

---

## 7. Decisions I need from you

1. Which MCU drives the TFT? (recommended: ESP32)
2. LoRa role: fallback uplink, site-to-site, or unused?
3. CAN role: which device and frames?
4. Ethernet (W5500): keep it for later, or drop it?
5. Publish error codes over MQTT (new `err` key in the `gw` block)?
6. Telemetry for ADS1115 and DI: new device ids in the payload? Names?
7. Branch name (suggestion: `hw-v2`) and whether to commit the current uncommitted work first.
