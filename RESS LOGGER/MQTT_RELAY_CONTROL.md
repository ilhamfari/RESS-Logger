# MQTT Relay Control Contract (v3)

This document defines the MQTT topics and JSON payloads used to control the
four relays on a RESS Logger board.

## MQTT connection

| Setting | Value |
|---|---|
| Broker | Configured by the board (default: `ressmqtt.sems.web.id:11833`) |
| MQTT version | 3.1.1 |
| Session | Clean session (`clean=true`) |
| Command QoS | 1 |
| Command retain | `false` |
| Acknowledgement QoS | 1 |
| Acknowledgement retain | `false` |

`{BoardID}` is replaced by the configured board ID, for example
`RB261107RFT001`.

## Topics

### Command topic

The board subscribes to:

```text
ress/{BoardID}/cmd
```

Example:

```text
ress/RB261107RFT001/cmd
```

### Acknowledgement topic

The board publishes command results to:

```text
ress/{BoardID}/cmd/ack
```

Example:

```text
ress/RB261107RFT001/cmd/ack
```

The web application should subscribe to the acknowledgement topic before
publishing a command.

## Relay mapping

| `deviceId` | STM32 channel | Output pin |
|---|---:|---|
| `relay1` | 1 | PE7 |
| `relay2` | 2 | PE8 |
| `relay3` | 3 | PE9 |
| `relay4` | 4 | PE10 |

Device IDs are case-sensitive and must exactly match `relay1`, `relay2`,
`relay3`, or `relay4`.

## Command payload

Publish this JSON object to the command topic:

```json
{
  "v": 3,
  "id": "dddfc412-5bfc-4c6d-8396-7821f547adf0",
  "deviceId": "relay1",
  "cmd": "set",
  "val": 1,
  "ts": 1794723290,
  "exp": 1794723320
}
```

### Command fields

| Field | Type | Required | Description |
|---|---|---|---|
| `v` | integer | Yes | Contract version. Must be `3`. |
| `id` | string | Yes | Unique command UUID, 1–64 characters. |
| `deviceId` | string | Yes | Target relay: `relay1` through `relay4`. |
| `cmd` | string | Yes | Operation. Currently only `set` is supported. |
| `val` | integer | Yes | Desired relay state: `1` = ON, `0` = OFF. |
| `ts` | integer | Yes | Command creation time as a UTC Unix timestamp in seconds. |
| `exp` | integer | Yes | Expiration time as a UTC Unix timestamp in seconds. |

The command is rejected when `exp < ts` or when the board's current UTC time
is later than `exp`.

Production commands should normally use a short validity period:

```text
exp = ts + 30
```

For manual testing, a longer period such as 300 seconds is recommended to
allow time to copy the payload into an MQTT client.

## Successful acknowledgement

The ESP32 forwards the requested state to the STM32. It publishes `done` only
after the STM32 confirms that the relay reached the requested state.

```json
{
  "v": 3,
  "id": "dddfc412-5bfc-4c6d-8396-7821f547adf0",
  "boardId": "RB261107RFT001",
  "result": "done",
  "reason": null,
  "ts": 1794723292
}
```

The acknowledgement `id` is identical to the command `id`. JSON `null` is
explicitly allowed for `reason` when the command succeeds.

## Rejected or failed acknowledgement

Rejected commands use `result: "rejected"` and include a machine-readable
reason:

```json
{
  "v": 3,
  "id": "dddfc412-5bfc-4c6d-8396-7821f547adf0",
  "boardId": "RB261107RFT001",
  "result": "rejected",
  "reason": "expired",
  "ts": 1794723366
}
```

Commands accepted by the ESP32 but not confirmed by the STM32 use
`result: "failed"`.

### Result and reason values

| Result | Reason | Meaning |
|---|---|---|
| `done` | `null` | STM32 confirmed the requested relay state. |
| `rejected` | `unsupported_version` | `v` is missing or is not `3`. |
| `rejected` | `invalid_payload` | A required field is missing or has the wrong type. |
| `rejected` | `unknown_device` | `deviceId` is not `relay1`–`relay4`. |
| `rejected` | `unsupported_command` | `cmd` is not `set`. |
| `rejected` | `invalid_value` | `val` is not integer `0` or `1`. |
| `rejected` | `expired` | The command expiration is invalid or has passed. |
| `rejected` | `device_busy` | The same relay already has a command awaiting confirmation. |
| `rejected` | `device_unavailable` | The relay command handler is unavailable. |
| `failed` | `state_mismatch` | STM32 confirmed a different state than requested. |
| `failed` | `stm32_timeout` | STM32 did not confirm the command within 10 seconds. |

Malformed JSON, or a command with a missing/oversized `id`, cannot be safely
correlated and therefore does not receive an acknowledgement.

## GoodWe inverter power control (`deviceId: "inv_gw"`)

The same command topic, payload and ACK format control the GoodWe GW10KT-DT.
`deviceId` is `inv_gw`, the same device ID used in MQTT telemetry (`d`).

| `val` | Action | Modbus write (slave 247, FC 0x10) |
|---:|---|---|
| `0` | Power Off | register 289 = 0 |
| `1` | Power On | register 288 = 0 |
| `2` | Restart | register 290 = 0 |

```json
{"v":3,"id":"<uuid>","deviceId":"inv_gw","cmd":"set","val":0,"ts":1794725652,"exp":1794725952}
```

`done` means the inverter echoed the Modbus write. For Power Off, the STM32
also confirms (up to 5 s) that the inverter left `on_grid`. Power On and
Restart report the state seen 1 s after the write, because the inverter needs
its own grid-reconnect time (it may take minutes to return to `on_grid`).
The ACK carries the inverter state in an extra field:

```json
{"v":3,"id":"<uuid>","boardId":"RB261107RFT001","result":"done","reason":null,"workMode":"standby","ts":1794725655}
```

Extra reasons (the relay reasons above also apply):

| Result | Reason | Meaning |
|---|---|---|
| `rejected` | `inverter_offline` | GoodWe offline, or acquisition disabled. Nothing was written. |
| `failed` | `modbus_exception` | Inverter refused the write. `modbusException` holds the code (e.g. `0x02`). |
| `failed` | `modbus_timeout` | Inverter did not answer the write. |
| `failed` | `verify_failed` | Power Off was accepted but the inverter is still `on_grid`. `workMode` holds the state. |
| `failed` | `stm32_timeout` | No answer from the STM32 within 15 s. |

`workMode` is `standby`, `on_grid`, `fault` or `unknown`. Only one inverter
command runs at a time (`device_busy` otherwise). Commands from the web page
(which requires the board ID typed exactly) are also published to `cmd/ack`
with an id starting `web-`.

## QoS 1 duplicate handling

MQTT QoS 1 provides at-least-once delivery, so the same command can arrive
more than once. The board uses `id` as the idempotency key:

- A duplicate received while the original command is pending is ignored.
- A recently completed duplicate is not executed again; its successful ACK is
  published again.
- Every new logical command must use a new UUID.

The recent-command cache is held in ESP32 RAM and is cleared by a reboot.

## Postman test procedure

1. Create an MQTT request and connect to `ressmqtt.sems.web.id:11833`.
2. Select MQTT 3.1.1 and enter the configured broker username/password.
3. Subscribe to `ress/{BoardID}/cmd/ack` with QoS 1.
4. Publish to `ress/{BoardID}/cmd` with QoS 1 and Retain disabled.
5. Use a fresh UUID and current UTC Unix timestamps for every test.

Generate a relay-ON test payload in PowerShell:

```powershell
$ts = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
@{
    v        = 3
    id       = [guid]::NewGuid().ToString()
    deviceId = "relay1"
    cmd      = "set"
    val      = 1
    ts       = $ts
    exp      = ($ts + 300)
} | ConvertTo-Json -Compress
```

Change `deviceId` to select another relay. Change `val` to `0` to turn the
selected relay OFF. For production web requests, change the expiration window
back to 30 seconds.

## End-to-end sequence

```text
Web/Postman                 ESP32                         STM32
     |                        |                             |
     |-- cmd (QoS 1) -------->|                             |
     |                        |-- CMD,RELAY,<ch>,<state> --->|
     |                        |                             |
     |                        |<-- ACK,RELAY,<ch>,<state> ---|
     |<-- cmd/ack (QoS 1) ----|                             |
     |                        |                             |
```

