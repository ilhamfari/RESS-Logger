#pragma once

#include <Arduino.h>

// Quectel EC200 4G/LTE module on the breakout header J14 (UART2, AT commands).
//
// PWR (GPIO45) is a power-enable level: high = module on, low = off. The module
// is kept on or off by the link mode (Wi-Fi only = off). process() starts it,
// restarts it when it hangs and reads the signal in the background.
// The console command `LTE` is for bring-up and tests.
namespace EC200 {

enum class State : uint8_t { OFF, STARTING, READY, RESTARTING, FAILED };

// What the background reading knows. Strings are empty when unknown.
struct Info {
    char rev[32];      // firmware revision of the module
    char sim[28];      // "READY", "SIM busy", "+CME ERROR: SIM not inserted" ...
    char plmn[8];      // country and network code of the SIM, e.g. 51010
    char op[32];       // operator name
    char tech[8];      // LTE, 3G, 2G
    char band[24];     // e.g. LTE BAND 3
    int reg;           // 1 home, 5 roaming, ...; ec200parse::kNone = unknown
    int rssi;          // dBm, ec200parse::kNone = unknown
    int rsrp;          // dBm (LTE)
    int rsrq;          // dB (LTE)
    int bars;          // 0 to 4
    uint32_t updated_ms;  // 0 = never read since the module started
};

void init();                              // pins; the power pin is set by begin()
void begin(uint8_t link_mode);            // power on or off by the link mode, after settings are loaded
void process();                           // from loop(): start, watch, read signal
void setLinkMode(uint8_t link_mode);      // the mode changed on the web page

State state();
const char *stateName(State s);
const Info &info();
bool registered();                        // the module is registered on a network

bool powerOn();                           // console: blocking, up to about 25 s
void powerOff();                          // console: blocking, up to about 12 s
void printStatus();                       // console: module, SIM, network and signal
void console(const char *args);           // the text after "LTE" in a console line

}  // namespace EC200
