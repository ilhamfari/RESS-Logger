# Phase 2 notes: Modbus x3 channels and universal conversion (partly done)

Branch `hw-v2`. STM32 firmware builds with no warnings in our files: 143.8 KB flash (13.7 %), 51.4 KB RAM (39.2 %).
The ESP32 changes are not compiled (PlatformIO is not installed here). Nothing was run on hardware.

## Why this was split

Part of phase 2 is pure logic and does not depend on your boards; part of it only makes sense once the hardware can time it. Done now: the pure logic and the 3-channel structure. Deferred: the non-blocking engine and the capacity rework (see the end).

## Done

**1. Universal Modbus core** (`Core/Src/modbus_core.c`, `Core/Inc/modbus_core.h`, no hardware access)
- CRC16 and automatic CRC for every request (`MbCore_AppendCrc`).
- Raw hex requests: `"11 03 00 6B 00 03"`, `"0x11,0x03,..."`, `"1103006B0003"` all give `11 03 00 6B 00 03 76 87`.
- Builders for read (01-04), write single register (06), write coil (05), write multiple (10).
- Strict response check: length, CRC, slave id, function, byte count, exception code.
- Data types (numbers 0-8 unchanged, new ones appended): U8/S8 high or low byte, U16/S16, U32/S32 and Float32 in the four byte orders ABCD, CDAB, BADC, DCBA, U64/S64/Float64 (published as float), single bit of a register (bit index in the `param` field), ASCII.

**2. Three RS485 channels** (`modbus_master.c`)
- Channel 1 = USART3 (RS485-1), channel 2 = USART1 (RS485-2), channel 3 = USART6 (RS485-3). Each has its own baud and framing; `ModbusDevice_t.channel` selects it.
- A device that goes offline raises E0704, E0804 or E0904 for its channel and clears when it answers again.
- The CRC code in `modbus_master.c` now calls the shared core.

**3. Point tables** (`configurable_modbus.c`)
- Values are decoded by the core, so all new data types work. A compile-time check keeps the two type lists identical.
- Each device has a `channel` (1..3), validated; inverter control uses the channel of the `inv_gw` device.
- Config frame `$CMD,CFGDEV` carries the channel as the last field (13 fields).

**4. ESP32 side**: device channel field and 23 data types in the web page (`/modbus`), config frame updated, stored-config version raised to 2.

**5. Console commands (for bring-up)**
- `MB <1..3> <hex>`: sends your request on that channel with the CRC added automatically and prints the answer and whether its CRC is valid. Example: `MB 1 11 03 00 6B 00 03`. It uses the channel's current baud/framing.
- `MBTEST`: runs the built-in self-test of the core with your example frames (prints PASS or FAIL).

## Not verified

- I could not run any C code here (no host compiler, and I was not allowed to install one). The expected values in the self-test were checked with an independent Python calculation (CRC `76 87` / `49 AD`, all four byte orders, bit and 8-bit values). The first thing to do on hardware is type `MBTEST`; if it prints FAIL, the C code (not the expected values) is wrong.
- Everything on the ESP32 side is uncompiled.

## Consequences to know

- **Saved ESP32 Modbus config is reset to defaults on first boot** (stored format changed). Defaults: both devices on RS485-1 (same as the old single bus).
- Still only **2 devices in total** (the point tables hold 2 slots). They can now sit on any of the 3 channels, but you cannot yet run 3 devices.
- The engine still waits for each reply (up to the computed wire time + 100 ms) before polling the next device, so the three channels are polled one after another, not at the same time.

## Deferred (and why)

| Item | Why not now |
|---|---|
| Non-blocking engine (UART interrupts, all channels in parallel) | Timing can only be judged with real devices and a scope; writing it blind risks subtle bugs |
| 16 devices / 256 points pool | Large data-model change across the point table, snapshot, SD log, UART frames and the ESP32; best done once, as its own step |
| ESP32 config storage on LittleFS (NVS is already near its 20 KB limit with 2 devices; 3+ will not fit) | Belongs with the pool change |
| Raw hex requests in the web config (the core is ready) | Needs the new point model |
| Modbus TCP | Depends on Ethernet phase |
| DI, ADS1115 reading | Phase 3 |
