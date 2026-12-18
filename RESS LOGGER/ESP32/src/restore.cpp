#include "restore.h"
#include "restore_logic.h"
#include "backup_blob.h"
#include "stm32_uart.h"

using RestoreLogic::Action;

namespace {

enum class State : uint8_t { RESOLVED, HOLD, LATER };

/* A silent STM32 (or an old firmware without backup support) costs a few seconds
 * of waiting per try: ask less and less often. */
constexpr uint32_t RETRY_FIRST_MS = 7500;
constexpr uint32_t RETRY_MAX_MS = 300000;
constexpr uint32_t PUSH_RETRY_MS = 30000;
constexpr const char *FLAG_SETUP_UNSENT = "su_unsent";   // the user saved a setup the STM32 did not take

SystemConfig *s_cfg = nullptr;
ModbusSystemConfig *s_modbus = nullptr;
IoSystemConfig *s_io = nullptr;

State s_settings = State::RESOLVED;
State s_setup = State::RESOLVED;
bool s_net_dirty = false;            // our settings are not (yet) in the STM32
uint32_t s_last_settings_try = 0, s_last_setup_try = 0, s_last_push_try = 0;
uint32_t s_settings_wait = RETRY_FIRST_MS, s_setup_wait = RETRY_FIRST_MS;

uint32_t slower(uint32_t wait) { return wait * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : wait * 2; }
bool s_restart = false;

uint8_t s_blob[BackupBlob::NET_MAX];

void *bigAlloc(size_t n) {
#ifdef ARDUINO_ARCH_ESP32
    void *p = ps_malloc(n);          // the 8 MB PSRAM first: these tables are large
    if (p != nullptr) return p;
#endif
    return malloc(n);
}

void restartNow() {
    s_restart = true;
#ifdef ARDUINO_ARCH_ESP32
    Serial.println("[RESTORE] Restarting to use the restored settings");
    delay(500);
    ESP.restart();
#endif
}

/* ---- network settings ---- */

bool flushSettings() {
    if (s_cfg == nullptr) return false;
    const size_t n = BackupBlob::buildNet(*s_cfg, s_blob, sizeof(s_blob));
    if (n == 0) {
        Serial.println("[RESTORE] The settings do not fit in the STM32 backup");
        return false;
    }
    const bool ok = STM32UARTBridge::backupPut(STM32UARTBridge::BACKUP_NET, s_blob,
                                               static_cast<uint16_t>(n), s_cfg->revision);
    Serial.printf("[RESTORE] Settings backup (revision %lu, %u bytes): %s\r\n",
                  static_cast<unsigned long>(s_cfg->revision), static_cast<unsigned>(n),
                  ok ? "stored in the STM32" : "NOT stored, will try again");
    return ok;
}

/* Takes the copy from the STM32. False if it cannot be used. */
bool pullSettings() {
    uint16_t size = 0;
    uint32_t stamp = 0;
    if (STM32UARTBridge::backupGet(STM32UARTBridge::BACKUP_NET, s_blob, sizeof(s_blob), size, stamp) !=
        STM32UARTBridge::BackupResult::OK) {
        return false;
    }
    SystemConfig copy = *s_cfg;
    if (!BackupBlob::parseNet(s_blob, size, copy)) return false;
    copy.revision = stamp;
    NVSConfigManager::updateDerivedTopics(copy);
    if (!NVSConfigManager::saveConfig(copy)) return false;
    *s_cfg = copy;
    Serial.printf("[RESTORE] Settings of revision %lu taken from the STM32 (board %s)\r\n",
                  static_cast<unsigned long>(stamp), s_cfg->board_id);
    return true;
}

void resolveSettings(bool at_boot) {
    s_last_settings_try = millis();
    const STM32UARTBridge::BackupInfo info = STM32UARTBridge::backupInfo(STM32UARTBridge::BACKUP_NET);
    bool same = false;
    if (info.present) {
        const size_t n = BackupBlob::buildNet(*s_cfg, s_blob, sizeof(s_blob));
        same = n == info.length && BackupBlob::checksum(s_blob, n) == info.crc;
    }
    Action action = RestoreLogic::settings(info.answered, info.present, info.stamp, s_cfg->revision, same);
    if (action == Action::PULL && !pullSettings()) {
        /* The copy is damaged. Ours, if the user made it, is then the better one. */
        Serial.println("[RESTORE] The settings copy in the STM32 cannot be read");
        action = s_cfg->revision > 0 ? Action::PUSH : Action::HOLD;
    }
    switch (action) {
    case Action::NONE:
        s_settings = State::RESOLVED;
        break;
    case Action::PUSH:
        s_settings = State::RESOLVED;
        s_net_dirty = !flushSettings();
        break;
    case Action::PULL:
        s_settings = State::RESOLVED;
        s_net_dirty = false;
        if (!at_boot) restartNow();      // Wi-Fi and MQTT are running with the old values
        break;
    case Action::HOLD:
        if (s_settings != State::HOLD) Serial.println("[RESTORE] STM32 not answering: waiting before sending any setting");
        s_settings = State::HOLD;
        break;
    case Action::LATER:
        s_settings = State::LATER;
        break;
    }
    s_settings_wait = s_settings == State::RESOLVED ? RETRY_FIRST_MS : slower(s_settings_wait);
}

/* ---- Modbus and input setup ---- */

/* Rebuilds the setup from the STM32 (and the names backup) and stores it here. */
bool pullSetup(uint32_t stm_revision) {
    ModbusSystemConfig *candidate = static_cast<ModbusSystemConfig *>(bigAlloc(sizeof(ModbusSystemConfig)));
    if (candidate == nullptr) return false;
    uint8_t *names = static_cast<uint8_t *>(bigAlloc(BackupBlob::NAMES_MAX));
    IoSystemConfig inputs;
    uint32_t revision = 0;
    bool ok = names != nullptr && STM32UARTBridge::readSetup(*candidate, inputs, revision) && revision == stm_revision;
    if (!ok) Serial.println("[RESTORE] Could not read the setup back from the STM32");

    if (ok) {
        uint16_t size = 0;
        uint32_t stamp = 0;
        const bool named = STM32UARTBridge::backupGet(STM32UARTBridge::BACKUP_NAMES, names, BackupBlob::NAMES_MAX,
                                                      size, stamp) == STM32UARTBridge::BackupResult::OK &&
                           stamp == revision && BackupBlob::applyNames(names, size, *candidate, inputs);
        if (!named) Serial.println("[RESTORE] No usable names in the STM32: using the keys as names");
        BackupBlob::fillMissingNames(*candidate, inputs);

        String reason;
        ModbusConfigManager::setInputsInUse(IoConfigManager::anyEnabled(inputs));
        ok = IoConfigManager::validate(inputs, reason) && ModbusConfigManager::validate(*candidate, reason);
        if (!ok) {
            Serial.printf("[RESTORE] The setup in the STM32 is not valid here: %s\r\n", reason.c_str());
            ModbusConfigManager::setInputsInUse(IoConfigManager::anyEnabled(*s_io));
        }
    }
    if (ok) {
        candidate->revision = revision - 1;     // save() raises it by one: the same number as the STM32's
        ok = IoConfigManager::save(inputs) && ModbusConfigManager::save(*candidate);
        if (!ok) Serial.println("[RESTORE] Could not store the restored setup");
    }
    if (ok) {
        *s_modbus = *candidate;
        *s_io = inputs;
        Serial.printf("[RESTORE] Setup of revision %lu taken from the STM32\r\n", static_cast<unsigned long>(revision));
    }
    free(candidate);
    free(names);
    return ok;
}

void resolveSetup() {
    s_last_setup_try = millis();
    uint32_t stm_revision = 0;
    const bool answered = STM32UARTBridge::setupRevision(stm_revision);

    /* A setup the user saved while the STM32 was away is newer than anything it holds. */
    if (answered && NVSConfigManager::getFlag(FLAG_SETUP_UNSENT) && stm_revision >= s_modbus->revision) {
        s_modbus->revision = stm_revision;
        ModbusConfigManager::save(*s_modbus);      // raises it to stm_revision + 1
    }
    Action action = RestoreLogic::setup(answered, stm_revision, s_modbus->revision);
    if (action == Action::PULL && !pullSetup(stm_revision)) action = Action::HOLD;   // never overwrite it blind

    switch (action) {
    case Action::NONE:
        s_setup = State::RESOLVED;
        (void)STM32UARTBridge::pushNames(*s_modbus);       // repairs a missing names copy
        break;
    case Action::PUSH:
        if (STM32UARTBridge::sendModbusConfig(*s_modbus)) {
            NVSConfigManager::setFlag(FLAG_SETUP_UNSENT, false);
            Serial.printf("[RESTORE] Setup of revision %lu sent to the STM32\r\n",
                          static_cast<unsigned long>(s_modbus->revision));
        }
        s_setup = State::RESOLVED;                         // main's resend logic retries a failed send
        break;
    case Action::PULL:
        s_setup = State::RESOLVED;
        (void)STM32UARTBridge::pushNames(*s_modbus);
        break;
    default:
        if (s_setup != State::HOLD) Serial.println("[RESTORE] STM32 not answering: waiting before sending the setup");
        s_setup = State::HOLD;
        break;
    }
    s_setup_wait = s_setup == State::RESOLVED ? RETRY_FIRST_MS : slower(s_setup_wait);
}

}  // namespace

void Restore::syncSettings(SystemConfig &cfg) {
    s_cfg = &cfg;
    resolveSettings(true);
}

void Restore::syncSetup(ModbusSystemConfig &modbus, IoSystemConfig &io) {
    s_modbus = &modbus;
    s_io = &io;
    resolveSetup();
}

void Restore::process() {
    if (s_cfg == nullptr || s_modbus == nullptr) return;
    const uint32_t now = millis();
    if (s_settings != State::RESOLVED && now - s_last_settings_try >= s_settings_wait) resolveSettings(false);
    if (s_setup == State::HOLD && now - s_last_setup_try >= s_setup_wait) resolveSetup();

    if (s_net_dirty && s_settings == State::RESOLVED && now - s_last_push_try >= PUSH_RETRY_MS) {
        s_last_push_try = now;
        s_net_dirty = !flushSettings();
    }
    if (s_setup == State::RESOLVED && !STM32UARTBridge::namesStored() && now - s_last_push_try >= PUSH_RETRY_MS) {
        s_last_push_try = now;
        (void)STM32UARTBridge::pushNames(*s_modbus);
    }
    /* The STM32 reports the same revision: the unsent mark has done its job. */
    uint32_t revision = 0, resets = 0;
    bool waiting = false;
    if (NVSConfigManager::getFlag(FLAG_SETUP_UNSENT) && STM32UARTBridge::getStmStatus(revision, waiting, resets) &&
        revision == s_modbus->revision) {
        NVSConfigManager::setFlag(FLAG_SETUP_UNSENT, false);
    }
}

bool Restore::settingsTrusted() { return s_settings != State::HOLD; }

bool Restore::mayPushSetup() { return s_setup != State::HOLD; }

void Restore::settingsChanged() {
    s_settings = State::RESOLVED;          // the user's word is final
    s_net_dirty = !flushSettings();
    s_last_push_try = millis();
}

void Restore::setupSaved(bool sent) {
    s_setup = State::RESOLVED;
    NVSConfigManager::setFlag(FLAG_SETUP_UNSENT, !sent);
}

bool Restore::restartRequested() { return s_restart; }
