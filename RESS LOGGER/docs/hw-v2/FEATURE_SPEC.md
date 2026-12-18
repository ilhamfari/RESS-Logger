# HW v2 feature spec: connectivity, sensors, logging, commands

Status: **design only. No source file has been changed.**
Companion files: [HW_V2_PLAN.md](HW_V2_PLAN.md) (hardware review, phases), [hw-v2-flowcharts.drawio](hw-v2-flowcharts.drawio) (pages 9-11 cover this spec).

Items marked **(assumption)** are my reading of your requirements. Please correct them before coding starts.

---

## 1. Requirements as I understood them

| # | Requirement | Where it is designed |
|---|---|---|
| 1 | Uplink modes: Wi-Fi, GSM, LoRa, Wi-Fi+GSM, Wi-Fi+LoRa, GSM+LoRa, Ethernet, selectable in the web UI | section 3 |
| 2 | Sources: RS485 x3, ADS1115 (4 ch), CAN, Modbus TCP via W5500; all configurable in the web UI; device count not fixed, limited by memory | sections 2, 4 |
| 3 | Standard Modbus RTU/TCP with automatic CRC; data conversion like the SCADACore hex converter | section 4 |
| 4 | ADS1115 4-20 mA converted with a coefficient | section 4.3 |
| 5 | Pipeline: read -> convert -> match parameter -> flash (temporary, overwritable) -> SD -> MQTT with the payload contract | section 5 |
| 6 | Log time always at second 00 even if the task runs late | section 5.2 |
| 7 | Unsent MQTT data is retried, FIFO, sent records are marked | section 5.4 |
| 8 | At most 10 relay/Modbus commands per board | section 6 |
| 9 | Keep all current web server configuration | section 7 |
| 10 | Respect memory limits of STM32, ESP32, EEPROM, flash | section 8 |

---

## 2. Capacity limits (memory-driven)

Terms (they are different things):
- **Device** = one slave. One Modbus slave id on an RS485 bus, or one IP address + unit id on Modbus TCP, counts as **one device**.
- **Point** = one value that is read, logged and published, with its own key (for example `mppt1_v`). It is **not** a register. A point can use 1 register (U16), 2 registers (U32 / Float32), 4 (64-bit) or up to 8+ (ASCII text).
- **Register** = what is read on the wire. Neighbouring registers are merged into one request (a Modbus read is limited to 125 registers, the firmware to 64 today).

Example: GoodWe today = 1 device, 31 points, about 36 registers read.

Proposed compile-time limits:

| Limit | Value | Meaning |
|---|---|---|
| Devices (RS485 + TCP together) | 16 | 16 slaves in total on the board |
| Points, one shared pool | 256 | 256 values in total across all devices, ADS1115 and CAN |
| Points per device | 64 | |
| Registers per read request | 64 | requests are merged automatically |
| CAN points / CAN rx IDs | 32 of the pool / 16 | |
| ADS1115 points | 4 (from the pool) | |
| Commands | 10 | section 6 |

### Payload size on the ESP32 (contract JSON)

One point in the contract is `{"k":"mppt1_v","v":412.5},`:

| Case | Bytes per point | 256 points | 16 device blocks + envelope |
|---|---|---|---|
| Typical (8-char key, 5-char value) | 26 | 6.7 KB | about 0.8 KB |
| Worst (12-char key, 12-char value) | 38 | 9.7 KB | about 0.8 KB |

So the **largest telemetry message is about 10.5 KB**, and I propose a hard cap of **12 KB**. The current 16 KB buffers are larger than needed; with this cap:

| ESP32 buffer | Size | Where |
|---|---|---|
| JSON output buffer | 12 KB | PSRAM |
| MQTT library buffers (read + write, 12 KB each) | 24 KB | PSRAM if possible; otherwise internal RAM, so check at build time |
| ArduinoJson document while building (about 90 B per point) | about 25 KB, freed after publish | PSRAM |
| **Peak for one publish** | **about 60 KB** | fine with 8 MB PSRAM |

If you later need more than 256 points, the message grows by about 40 bytes per point, so 12 KB would no longer be enough. Raising the points means raising the cap, with the same cost per point.

Each extra 100 points costs about 12 KB STM32 RAM, 4 KB EEPROM, 25 KB ESP32 PSRAM and 4 KB of JSON buffer.

---

## 3. Connectivity modes

`link_mode` is a web setting, 1 to 7:

| Mode | Active path | Notes |
|---|---|---|
| 1 Wi-Fi | ESP32 Wi-Fi -> MQTT | what you have today |
| 2 GSM | ESP32 + EC200 (PPP) -> MQTT | EC200 powered only when needed |
| 3 LoRa | ESP32 + RFM95W -> LoRa gateway -> MQTT | gateway republishes the contract JSON |
| 4 Wi-Fi + GSM | Wi-Fi first, GSM when Wi-Fi/broker is down | failover (confirmed), not simultaneous |
| 5 Wi-Fi + LoRa | Wi-Fi first, LoRa fallback | same |
| 6 GSM + LoRa | GSM first, LoRa fallback | same |
| 7 Ethernet | STM32 + W5500 -> MQTT | MQTT client runs on the STM32 |

Rules:
- One FIFO and one active link at a time. A record is marked SENT when any link delivers it. Sending on two links at once would duplicate data and cost GSM traffic.
- **LoRa cannot carry the full JSON.** A frame is at most 255 bytes. Only points flagged "lora" are sent (about 40 points in 200 bytes: index + value). Airtime for 200 bytes: 0.32 s at SF7, 1.0 s at SF9, 1.9 s at SF10, 7.2 s at SF12. At 1 record per minute SF7-SF10 is comfortable, SF12 is not. A receiving gateway is needed and is outside this board.
- **Ethernet mode** means the STM32 builds the contract JSON and handles MQTT commands itself. It needs about 15-25 KB flash and an 8 KB buffer (or streaming); the ESP32 is then optional (web UI, OTA, display). I plan it as the last phase.
- **GSM-only and LoRa-only turn the Wi-Fi client off.** Keep a provisioning AP (button or boot window) so the web UI stays reachable.
- All modes keep the payload contract unchanged.

---

## 4. Data sources and conversion

### 4.1 Universal Modbus RTU (RS485 x3)

Standard framing: master sends a request, slave answers. Example from your message:
- Request `11 03 00 6B 00 03` + CRC `76 87`
- Response `11 03 06 AE 41 56 52 43 40` + CRC `49 AD`

(I checked both CRC values: poly 0xA001, init 0xFFFF, sent low byte first.)

Each read is configured in one of two ways:
1. **Raw hex**: you type the frame without CRC (`11 03 00 6B 00 03`); the firmware appends the CRC automatically. This applies to every request, including commands.
2. **Guided**: slave id, function code, start address, quantity.

Function codes: read 01, 02, 03, 04; write 05, 06, 0F, 10. The firmware checks slave id, function code, byte count and CRC of every response and records an exception code (E07xx..E09xx).

Per channel: baud, framing (8N1 / 8N2 / 8E1), response timeout and one retry. The three channels run at the same time (flowchart page 4).

### 4.2 Conversion (SCADACore-style)

A point is defined by **byte offset in the response data** (or register address), **data type**, **byte order**, then `value = raw x scale + offset`, rounded to `decimals`.

I could not read the converter page (it loads its options with JavaScript), so this list is the standard set; **please confirm it matches the converter's drop-downs**:

| Group | Types |
|---|---|
| 8-bit | U8, S8 (high or low byte of a register) |
| 16-bit | U16, S16, with optional byte swap |
| 32-bit | U32, S32, Float32, each in orders ABCD, CDAB, BADC, DCBA |
| 64-bit | U64, S64, Float64 |
| Bits | bit n of a register, coil, discrete input |
| Text | ASCII (n characters), raw hex |

Example on `AE 41 56 52 43 40`: U16 = 44609, 22098, 17216; U32 ABCD = 2923517522; U32 CDAB = 1448259137.

The current firmware supports U16, S16, U32/S32 (two orders), Float32 (ABCD, CDAB) and ASCII, so this is an extension, not a rewrite.

### 4.3 ADS1115 and 4-20 mA

What your image shows for each input (AIN0 shown, AIN1-3 are identical):

```
AIN0 -> F1 fuse 15 V 0.5 A -> R6 100 R/2 W -> node -> R10 175 k -> R11 75 k -> GND
                                              |                   |
                                         D2 SMBJ5348B (clamp)     +-> U6A buffer (+) -> ADS1115
```

So the input is a **0-10 V voltage input**: 10 V becomes 3.0 V at the buffer (ratio 75/250 = 0.3). Input resistance is about 250 kohm. There is **no shunt resistor on the board**, so a 4-20 mA sensor needs an external shunt across the input terminals.

**Definition I propose: 500 ohm external shunt (0.1 % or better, 0.25 W).**

| Loop current | Voltage at input | Voltage at ADS1115 |
|---|---|---|
| 4 mA | 2.0 V | 0.6 V |
| 12 mA | 6.0 V | 1.8 V |
| 20 mA | 10.0 V | 3.0 V |

Reasons: it uses the full 0-10 V range, 20 mA gives exactly 10 V (below the 11 V clamp), and with the +-4.096 V range the 16 mA span is about 19,700 counts (0.8 uA per count). A 250 ohm shunt also works but halves the resolution. The shunt value is a setting per channel, so you can use another one.

The 250 kohm input is in parallel with the shunt, which reads about 0.2 % low at 500 ohm; the coefficient absorbs this.

```
V_adc = counts x 0.125 mV            (range +-4.096 V)
V_in  = V_adc / 0.3
mA    = V_in / shunt_ohms x 1000      (4-20 mA mode)
value = mA x coefficient + offset
```

For a 0-100 unit range: coefficient = 100 / 16 = 6.25 and offset = -25. If you want the plain `mA x coefficient` form, set the offset to 0.
In 0-10 V mode: `value = V_in x coefficient + offset`.

Fault rule (no null data): in 4-20 mA mode a reading below 3.6 mA (open loop) or above 21 mA is **not published** and reports error E0504.

Per channel settings in the web UI: mode (default 0-10 V), shunt ohms, coefficient, offset, unit, key. First release implements the 0-10 V mode only.

**Hardware check on this input:** D2 is drawn as a triangle pointing to GND, i.e. anode at the signal. A clamp diode of this type must have its **cathode at the signal and anode at GND**. If it is really like this in KiCad, it conducts forward at about 0.7 V and would clamp every input to under 1 V. D3, D4 and D5 look the same. Please open the symbol in KiCad and check the cathode side (SMBJ5348B is an 11 V zener).

### 4.4 CAN (MCP2515 on the ESP32)

Points are defined by CAN id, start byte, length, data type, byte order, scale and offset. The ESP32 converts frames and forwards the latest values to the STM32 (UART frames), which stores them in the same point pool. The role of CAN (which device, which ids) is still open.

### 4.5 Modbus TCP (W5500)

Same PDU as RTU, with the MBAP header (transaction id, protocol 0, length, unit id) and **no CRC**. Up to 4 client sockets are reserved for it; the W5500 has 8 sockets and 32 KB of buffers.

---

## 5. Logging pipeline

### 5.1 Flow (flowchart page 9)

1. Each source is read with its own poll period (independent of the log interval).
2. Values are converted and matched to their parameter (key, device, publish flag) into a **source cache** (value, age, valid).
3. At every log boundary the STM32 takes a snapshot from the cache. A value older than `max_age` is **omitted**, never sent as null.
4. The record is written to the **W25Q128 ring** as PENDING.
5. All points are appended to the SD card CSV (permanent archive).
6. The publish worker sends the oldest PENDING record and marks it SENT after the PUBACK.

### 5.2 Log time is always :00

Every record is stamped `floor(epoch, interval)`. If the task runs at 01:10:12 the record is written as 01:10:00. This is how the current firmware already works (the ESP32 queues the slot and the STM32 sets second = 0); in HW v2 the **STM32 owns the schedule from its RTC**, so logging continues when the ESP32 is down or in Ethernet mode. After a long outage only the newest elapsed slot is logged (no burst), as today.

### 5.3 Flash ring (W25Q128, 16 MB)

| Area | Size | Use |
|---|---|---|
| Reserved | first 1 MB | key lists per config revision, relay state, counters |
| Ring | 15 MiB (15,728,640 B) | log records in fixed slots |

Record = 24 B header + bitmap + 5 B per logged point (type, value). The header has a committed flag and a SENT flag; clearing the SENT bit needs no erase. Slot size is a power of two chosen from the configured point count:

| Logged points | Slot | Records | Days at 1 record/min | Days at 5 min |
|---|---|---|---|---|
| up to 40 | 256 B | 61,440 | 42.7 | 213 |
| up to 90 | 512 B | 30,720 | 21.3 | 107 |
| up to 200 | 1 KB | 15,360 | 10.7 | 53 |
| up to 256 | 2 KB | 7,680 | 5.3 | 27 |

Wear is not a concern: every sector is erased once per ring pass (100,000 cycles per sector). When the ring is full the oldest record is overwritten; if it was still PENDING the loss is reported as error E0305.

Records carry the config revision. If the point table changes while records are unsent, the old key list is loaded for those records, so keys never get mixed up.

### 5.4 FIFO and retry

- Strict first-in first-out, one record in flight, QoS 1.
- On failure: retry with backoff 5 s, 10 s, 20 s, then 60 s. Newer records wait behind the oldest one, so nothing is spammed or reordered.
- Order of replay after an outage is oldest first, as today (`$REQ,PENDING` / `$ACK,TELE`).

### 5.5 SD card

CSV per day, one row per record, all points, header written per config revision. The SD card is the long-term archive; the flash ring is only the send buffer. At 100 points a row is about 1.2 KB, so about 1.7 MB per day.

---

## 6. Commands (maximum 10 per board)

"10 commands" means 10 command definitions per board, shared by relays and Modbus writes (confirmed). With the two relays that leaves 8 Modbus commands.

A command has a key (the MQTT `deviceId`), a type, and for Modbus writes the channel, slave, function (05, 06, 10) and up to 4 value entries. The inverter control you already have fits as one command:

| `val` | Register | Data |
|---|---|---|
| 0 | 289 | 0 (power off) |
| 1 | 288 | 0 (power on) |
| 2 | 290 | 0 (restart) |

with an optional verify read (register 564, expected value). Memory: about 40 bytes per command, 400 bytes in total. The MQTT contract (`v`, `id`, `deviceId`, `cmd`, `val`, `ts`, `exp`, ack on `cmd/ack`) stays unchanged. Relays 3 and 4 are removed because the board only has two.

---

## 7. Web server

**All current settings and pages stay.** Existing routes and form field names remain unchanged: `/settings` (Wi-Fi, MQTT server/port/user/pass, board id, send interval, topics, OTA manifest URL), `/modbus` (device slots, GoodWe / Larkin / Sungrow templates, point table, enable and publish flags), relay toggle, restart, `/api/status`, Wi-Fi scan, NTP sync, OTA update page and upload.

New pages or sections (additions only):
- Connectivity: `link_mode`, GSM APN/credentials, LoRa frequency/SF/points.
- RS485 channels 1-3 and Modbus TCP devices (raw hex or guided, types, scale).
- ADS1115 channels (mode, shunt, coefficient).
- CAN ids and points.
- Commands (up to 10).
- Storage / health: ring fill, SD state, active error codes.

Config master copy is stored on the ESP32 in LittleFS (not NVS: 256 points would not fit the 20 KB NVS partition) and pushed to the STM32, which keeps its own copy in EEPROM so logging works without the ESP32.

**Added 18 Dec 2026:** the STM32 EEPROM is also the backup of everything else the user sets (network, MQTT, names, units). The two backup areas sit just below the input setup (see `settings_store.c`). A replaced or erased ESP32 reads them back at boot and never overwrites them with defaults (HANDOVER section 9).

---

## 8. Memory budgets

### 8.1 STM32F407 RAM (192 KB: 128 KB SRAM + 64 KB CCM)

For the proposed limits (256 points, 16 devices, 10 commands):

| Item | Size |
|---|---|
| Point config 256 x 40 B | 10.2 KB |
| Staging copy for safe config update | 10.7 KB |
| Source cache (values + age) 256 x 12 B | 3.1 KB |
| Snapshot buffers (live, replay, SD) 3 x 1.3 KB | 3.9 KB |
| Devices, commands, read plans | 1.7 KB |
| Modbus buffers (3 RTU + 4 TCP) | 2.2 KB |
| CSV row buffer | 4 KB |
| JSON buffer (Ethernet mode, 12 KB cap) | 12 KB |
| Existing (FatFS, USB, ESP link, health) | about 13 KB |
| Stack | 4 KB |
| **Total** | **about 64 KB (33 % of 192 KB)** |

About 35 KB of this (config, staging, cache, snapshots, CSV row) is CPU-only and goes into **CCM**, leaving about 25 KB of main SRAM. Check that the SD/SPI driver does not DMA out of CCM.
STM32 flash code: about 130 KB today, estimate under 300 KB with all features (limit 1 MB).

### 8.2 EEPROM 24C256 (32 KB)

| Address | Size | Use |
|---|---|---|
| 0x0000-0x07FF | 2 KB | system header, health slots, ring checkpoints (rotating), 10 commands |
| 0x0800-0x3FFF | 14 KB | config copy A |
| 0x4000-0x77FF | 14 KB | config copy B (alternate on update, CRC checked) |
| 0x7800-0x7FFF | 2 KB | spare |

Config is about 11 KB at the proposed limits, so each copy fits. Updating 14 KB takes about 1.1 s (64-byte pages). Ring checkpoints rotate over 32 slots so wear stays far below the 1,000,000-cycle limit.

### 8.3 W25Q128 and SD

See section 5.3 (ring and reserved area) and 5.5 (SD).

### 8.4 ESP32-S3 (WROOM-2 octal flash/PSRAM)

| Item | Budget |
|---|---|
| Config on LittleFS (256 points with labels and units) | about 60 KB file, partition has 3.5 MB |
| Parsing / editing config in the web server | about 50 KB, allocated in PSRAM, page sent in chunks (never one giant String) |
| Telemetry JSON + MQTT buffers | 12 KB + 2 x 12 KB (see section 2), PSRAM |
| GSM PPP stack when active | about 40-60 KB internal RAM |
| LoRa + CAN drivers | under 4 KB each |
| Two OTA app slots | 6.5 MB each |

---

## 9. Decisions and open items

**Decided**
1. Pair modes are **failover** (first listed is primary).
2. 10 commands = 10 definitions, **including** the 2 relays.
3. Data-type list in 4.2 is accepted.
4. **LoRa receiver / gateway: not decided yet.** Kept as a note; LoRa is developed after the other modes.
5. **CAN device and ids: not decided yet.** Kept as a note; CAN points use the shared pool when defined.
6. **Ethernet mode (MQTT on the STM32) is built last.**
7. **ADS1115 uses 0-10 V mode for now** (`value = V_in x coefficient + offset`). The 4-20 mA mode (500 ohm external shunt, section 4.3) stays in the design as a later option and is not built first.
8. **Limits accepted:** 16 devices (slaves), 256 points (values), 64 points per device, 12 KB payload cap.

**Still open**
- Check clamp diode D2-D5 orientation in KiCad (section 4.3).
- LoRa receiver, CAN device and ids (kept as notes).
- Hardware items in HW_V2_PLAN.md section 2 (I2C pull-ups, ESP32 EN, BOOT0, 3.3 V divider).
- Branch name and whether to commit the current work first.
