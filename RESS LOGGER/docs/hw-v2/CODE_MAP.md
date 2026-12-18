# Code map - where is the main code?

There are **two programs** that talk over a UART. Start with the two entry points below.

## STM32F407 firmware (C, HAL, bare-metal loop - no RTOS)

**Entry point:** [Core/Src/main.c](../../Core/Src/main.c) `main()`
It initialises the clocks and peripherals (CubeMX-generated), then runs the whole program in a loop:

```c
W5500_Port_Init();
RESS_App_Init();            // starts everything
Relay_RestoreFromFlash();
while (1) {
    HAL_IWDG_Refresh(&hiwdg);
    AT_Console_Process();   // USB console commands
    RESS_App_Process();     // the application
}
```

**The application:** [Core/Src/ress_app.c](../../Core/Src/ress_app.c) - this is the file that ties everything together.
- `RESS_App_Init()` (line ~339): reads the RTC, starts relays, the Modbus engine, the configurable Modbus tables, the SD logger and the ESP bridge.
- `RESS_App_Process()` (line ~388): one pass of the work: `Modbus_Poll()`, time refresh, `ESP_Bridge_Process()`.
- `s_handlers` (line ~324): callback table. When the ESP32 sends a command (relay, inverter, time, telemetry request) the bridge calls these functions, for example `OnReqTele`, `OnCmdRelay`, `OnCmdInv`.
- `TakeSnapshot()` / `SnapshotAndLog()`: build one telemetry snapshot and write it to the SD card.

### Data flow (acquisition to MQTT)

```
modbus_master.c  --poll-->  configurable_modbus.c (decode points)
        |                                  |
        +------------ Modbus_Poll() -------+
                                           v
ress_app.c  TakeSnapshot()  -->  datalogger.c (SD, pending/sent)
                                           |
                                           v
esp_bridge.c  ($DATA,... frames over USART3 today)  -->  ESP32
```

### Module guide

| File | Role |
|---|---|
| `main.c`, `gpio.c`, `usart.c`, `spi.c`, `i2c.c`, `iwdg.c`, `stm32f4xx_*` | CubeMX-generated hardware setup. Pin changes start in `RESS LOGGER.ioc` |
| `ress_app.c` | **Application glue** (above) |
| `ress_config.h` | Constants: device id, Modbus baud, poll times, relay count |
| `ress_snapshot.h` | `RessSnapshot_t`: the data record that is logged and sent |
| `modbus_master.c` | Modbus RTU engine: one global UART, blocking read/write, device round-robin |
| `configurable_modbus.c` | Runtime-configured devices and points (staged by the ESP32), decode, inverter control (`CM_InverterControl`) |
| `inverters.c`, `power_meter.c` | Older fixed GoodWe / Sungrow / meter drivers |
| `esp_bridge.c` | UART protocol to the ESP32: frames `$...*XX`, commands and `DATA` frames |
| `datalogger.c`, `sd_spi.c` | SD card logging with pending/sent tracking and replay |
| `relay.c`, `w25q16.c` | Relays and their persisted state in SPI flash |
| `ds3231.c` | External RTC |
| `ads1115.c`, `ress_sensors.c`, `at24c256.c` | ADC and EEPROM drivers. **Not called by the app yet**; only the console `CHECK` uses them |
| `w5500_port.c`, `ethernet.c`, `eth_raw.c`, `eth_bridge.c` | Ethernet chip, its own address (DHCP / fixed), and the frame bridge to the ESP32 (see HANDOVER section 11) |
| `at_console.c`, `usb_cdc_stdio.c` | USB console |

## ESP32-S3 firmware (C++, Arduino, PlatformIO)

**Entry point:** [ESP32/src/main.cpp](../../ESP32/src/main.cpp) `setup()` (line ~102) and `loop()` (line ~198).

| File | Role |
|---|---|
| `main.cpp` | Startup order and the main loop; telemetry scheduling |
| `stm32_uart.cpp` | Serial link to the STM32: send commands, parse `DATA` frames into a snapshot |
| `mqtt_client.cpp` | MQTT: connect, command contract v3 (`relayN`, `inv_gw`, `fwupdate`), telemetry JSON, ACKs |
| `inv_control.cpp` | Inverter power command state machine |
| `modbus_config.cpp` | Device/point tables and templates (GoodWe, Larkin meter, Sungrow) |
| `nvs_config.cpp`, `gateway_wifi.cpp`, `ntp_time.cpp` | Saved settings, Wi-Fi/AP, time |
| `web_server.cpp` | Settings/diagnostic web pages |
| `ota_manager.cpp` | Firmware update |
| `display_status.cpp` | Small status display |

## How to follow one thing end to end

- *A telemetry value:* `configurable_modbus.c` (decode) -> `ress_app.c TakeSnapshot` -> `datalogger.c` (SD) -> `esp_bridge.c SendGenericSnapshot` -> `stm32_uart.cpp` (parse) -> `mqtt_client.cpp publishTelemetry`.
- *A relay command:* `mqtt_client.cpp onMqttMessage` -> `STM32UARTBridge` -> `esp_bridge.c` command parser -> `ress_app.c OnCmdRelay` -> `relay.c`.

## What HW v2 touches

The new board moves almost every pin and adds two Modbus channels, so the files most affected are `.ioc`/`gpio.c`/`usart.c`/`spi.c`, `modbus_master.c`, `configurable_modbus.c`, `relay.c` (4 -> 2), `esp_bridge.c` and `ress_app.c` (ESP link moves from USART3 to USART2). The ESP32 side gains EC200, LoRa, CAN and display modules. See [HW_V2_PLAN.md](HW_V2_PLAN.md).
