#pragma once

#include <stdint.h>

/* Who is right when the ESP32 and the STM32 both hold a setup?
 *
 * The STM32 EEPROM is the safe place: it keeps a copy of everything the user
 * entered. A new or erased ESP32 holds only factory defaults and must take the
 * copy back; it must never overwrite it. A number that counts the user's saves
 * (the "revision") tells which side is newer. Nothing here touches hardware, so
 * the PC tests run it as it is. */
namespace RestoreLogic {

enum class Action : uint8_t {
    NONE,    // the same on both sides
    PUSH,    // send ours to the STM32
    PULL,    // take the STM32's
    HOLD,    // the STM32 does not answer and ours are only defaults: send nothing, try again
    LATER,   // the STM32 does not answer, ours were made by the user: keep them, try again
};

/* Modbus and input setup. 'stm_revision' 0 means the STM32 holds none.
 * Only a strictly newer side wins. */
inline Action setup(bool answered, uint32_t stm_revision, uint32_t my_revision) {
    if (!answered) return Action::HOLD;
    if (stm_revision == 0) return Action::PUSH;
    if (stm_revision > my_revision) return Action::PULL;
    if (stm_revision < my_revision) return Action::PUSH;
    return Action::NONE;
}

/* Network, MQTT and the other settings. 'my_revision' 0 = factory defaults.
 * With the same revision but other content the STM32 wins: it was written by a
 * save, ours might come from another board. */
inline Action settings(bool answered, bool stm_has_copy, uint32_t stm_stamp, uint32_t my_revision,
                       bool same_content) {
    if (!answered) return my_revision == 0 ? Action::HOLD : Action::LATER;
    if (!stm_has_copy) return Action::PUSH;
    if (stm_stamp > my_revision) return Action::PULL;
    if (stm_stamp < my_revision) return Action::PUSH;
    return same_content ? Action::NONE : Action::PULL;
}

}  // namespace RestoreLogic
