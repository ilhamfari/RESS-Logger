#pragma once

#include <Arduino.h>

/**
 * GoodWe inverter power control (0 = off, 1 = on, 2 = restart).
 *
 * One command at a time. The command goes to the STM32 as $CMD,INV,<a>; the
 * STM32 performs the Modbus write, verifies the work mode and answers with
 * $ACK,INV / $ERR,INV. The result is kept for the web page and published to
 * ress/<BoardID>/cmd/ack with the same id as the command.
 */
enum class InvState : uint8_t { Idle, Pending, Done, Failed, Rejected };

struct InvStatus {
    InvState state;
    char id[65];
    uint8_t action;
    char source[5];       // "mqtt" or "web"
    char reason[24];      // machine-readable (null when Done)
    char work_mode[12];   // standby / on_grid / fault / unknown, or empty
    char modbus_exc[8];   // e.g. 0x02, or empty
    char message[96];     // human readable text for the web page
};

class InverterControl {
public:
    static void init();
    static void process();

    // Start a command. Returns nullptr when accepted, otherwise the rejection
    // reason (device_busy, device_unavailable, invalid_value). A rejection is
    // not published here; the caller decides (MQTT publishes, web shows it).
    static const char *start(const char *id, uint8_t action, const char *source);

    // true if this id was already completed (QoS 1 redelivery); re-publishes its ack.
    static bool republishIfCompleted(const char *id);
    static bool isPendingId(const char *id);

    static const InvStatus &status();
    static const char *actionName(uint8_t action);

    // Called by STM32UARTBridge.
    static void onStm32Result(uint8_t action, bool ok, const char *reason, const char *detail);
};
