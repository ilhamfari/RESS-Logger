#include "inv_control.h"
#include "mqtt_client.h"
#include "stm32_uart.h"

// The STM32 blocks for up to ~7 s (write + verification window).
static constexpr uint32_t INV_TIMEOUT_MS = 15000U;
static constexpr size_t RECENT_COUNT = 4;

static InvStatus s_st;
static uint32_t s_started_ms = 0;

struct RecentInv {
    bool valid;
    char id[65];
    InvState state;
    char reason[24];
    char work_mode[12];
    char modbus_exc[8];
};
static RecentInv s_recent[RECENT_COUNT];
static size_t s_recent_next = 0;

const char *InverterControl::actionName(uint8_t action) {
    switch (action) {
    case 0: return "Power Off";
    case 1: return "Power On";
    case 2: return "Restart";
    default: return "Unknown";
    }
}

void InverterControl::init() {
    memset(&s_st, 0, sizeof(s_st));
    memset(s_recent, 0, sizeof(s_recent));
    s_st.state = InvState::Idle;
}

const InvStatus &InverterControl::status() { return s_st; }

static void publishState(const InvStatus &st) {
    const char *result = (st.state == InvState::Done)     ? "done"
                         : (st.state == InvState::Failed) ? "failed"
                                                          : "rejected";
    MQTTManager::publishCommandResult(st.id, result,
                                      st.state == InvState::Done ? nullptr : st.reason,
                                      st.work_mode[0] ? st.work_mode : nullptr,
                                      st.modbus_exc[0] ? st.modbus_exc : nullptr);
}

static void finish(InvState state, const char *reason, const char *work_mode,
                   const char *modbus_exc, const char *message) {
    s_st.state = state;
    strlcpy(s_st.reason, reason ? reason : "", sizeof(s_st.reason));
    strlcpy(s_st.work_mode, work_mode ? work_mode : "", sizeof(s_st.work_mode));
    strlcpy(s_st.modbus_exc, modbus_exc ? modbus_exc : "", sizeof(s_st.modbus_exc));
    strlcpy(s_st.message, message, sizeof(s_st.message));

    RecentInv &r = s_recent[s_recent_next];
    r.valid = true;
    strlcpy(r.id, s_st.id, sizeof(r.id));
    r.state = state;
    strlcpy(r.reason, s_st.reason, sizeof(r.reason));
    strlcpy(r.work_mode, s_st.work_mode, sizeof(r.work_mode));
    strlcpy(r.modbus_exc, s_st.modbus_exc, sizeof(r.modbus_exc));
    s_recent_next = (s_recent_next + 1U) % RECENT_COUNT;

    Serial.printf("[INV] id=%s %s -> %s\r\n", s_st.id, InverterControl::actionName(s_st.action),
                  s_st.message);
    publishState(s_st);
}

const char *InverterControl::start(const char *id, uint8_t action, const char *source) {
    if (action > 2) return "invalid_value";
    if (s_st.state == InvState::Pending) return "device_busy";

    memset(&s_st, 0, sizeof(s_st));
    strlcpy(s_st.id, id, sizeof(s_st.id));
    s_st.action = action;
    strlcpy(s_st.source, source, sizeof(s_st.source));

    // Mark pending first so a very fast reply cannot be lost.
    s_st.state = InvState::Pending;
    s_started_ms = millis();
    snprintf(s_st.message, sizeof(s_st.message), "%s sent, waiting for inverter...",
             actionName(action));

    if (!STM32UARTBridge::sendInverterCommand(action)) {
        s_st.state = InvState::Idle;
        return "device_unavailable";
    }
    Serial.printf("[INV] id=%s %s started (%s)\r\n", id, actionName(action), source);
    return nullptr;
}

bool InverterControl::isPendingId(const char *id) {
    return s_st.state == InvState::Pending && strcmp(s_st.id, id) == 0;
}

bool InverterControl::republishIfCompleted(const char *id) {
    for (const RecentInv &r : s_recent) {
        if (r.valid && strcmp(r.id, id) == 0) {
            const char *result = (r.state == InvState::Done)     ? "done"
                                 : (r.state == InvState::Failed) ? "failed"
                                                                 : "rejected";
            MQTTManager::publishCommandResult(r.id, result,
                                              r.state == InvState::Done ? nullptr : r.reason,
                                              r.work_mode[0] ? r.work_mode : nullptr,
                                              r.modbus_exc[0] ? r.modbus_exc : nullptr);
            return true;
        }
    }
    return false;
}

void InverterControl::onStm32Result(uint8_t action, bool ok, const char *reason,
                                    const char *detail) {
    if (s_st.state != InvState::Pending || action != s_st.action) {
        Serial.println("[INV] Ignoring STM32 inverter reply (no matching pending command)");
        return;
    }

    char msg[96];
    const char *name = actionName(action);

    if (ok) {
        // detail = work mode seen by the STM32 after the write.
        if (action == 0) {
            snprintf(msg, sizeof(msg), "%s OK. Inverter state: %s", name, detail);
        } else {
            snprintf(msg, sizeof(msg),
                     "%s accepted by inverter. State now: %s (it may need minutes to reconnect)",
                     name, detail);
        }
        finish(InvState::Done, nullptr, detail, nullptr, msg);
    } else if (strcmp(reason, "OFFLINE") == 0) {
        finish(InvState::Rejected, "inverter_offline", nullptr, nullptr,
               "Inverter offline or GoodWe acquisition disabled");
    } else if (strcmp(reason, "INVALID") == 0) {
        finish(InvState::Rejected, "invalid_value", nullptr, nullptr, "Invalid command");
    } else if (strcmp(reason, "EXC") == 0) {
        snprintf(msg, sizeof(msg), "Rejected by inverter (Modbus exception %s)", detail);
        finish(InvState::Failed, "modbus_exception", nullptr, detail, msg);
    } else if (strcmp(reason, "VERIFY") == 0) {
        snprintf(msg, sizeof(msg), "Written but state unchanged (still %s)", detail);
        finish(InvState::Failed, "verify_failed", detail, nullptr, msg);
    } else {
        finish(InvState::Failed, "modbus_timeout", nullptr, nullptr, "Inverter did not respond");
    }
}

void InverterControl::process() {
    if (s_st.state == InvState::Pending && millis() - s_started_ms >= INV_TIMEOUT_MS) {
        finish(InvState::Failed, "stm32_timeout", nullptr, nullptr,
               "No answer from logger board (STM32)");
    }
}
