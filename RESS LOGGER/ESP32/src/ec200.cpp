#include "ec200.h"

#include <HardwareSerial.h>

#include "config.h"
#include "ec200_parse.h"
#include "gateway_status.h"

namespace {

using namespace ec200parse;

HardwareSerial s_uart(EC200_UART_NUM);
bool s_open = false;

constexpr uint32_t BOOT_TIMEOUT_MS = 40000UL;      // no answer after power-on: cut the power once more
constexpr uint32_t CYCLE_LOW_MS = 3000UL;          // power low time of a restart
constexpr uint8_t MAX_FAILS = 3;                   // restarts in a row before giving up
constexpr uint32_t RETRY_AFTER_FAIL_MS = 600000UL; // then try again after 10 minutes
constexpr uint32_t POLL_OK_MS = 15000UL;           // signal reading, registered
constexpr uint32_t POLL_SEARCH_MS = 5000UL;        // signal reading, not registered yet
constexpr int STEPS = 8;                           // AT commands of one reading cycle

EC200::State s_state = EC200::State::OFF;
EC200::Info s_info;
uint32_t s_state_ms = 0, s_last_try = 0, s_cycle_ms = 0;
uint8_t s_fails = 0, s_silent = 0;
int s_step = -1;                                   // -1 = waiting for the next cycle

void clearInfo() {
    memset(&s_info, 0, sizeof(s_info));
    s_info.reg = s_info.rssi = s_info.rsrp = s_info.rsrq = kNone;
}

void openUart() {
    if (s_open) return;
    s_uart.setRxBufferSize(1024);
    s_uart.begin(EC200_BAUD, SERIAL_8N1, EC200_RX_PIN, EC200_TX_PIN);
    s_open = true;
}

void closeUart() {
    if (!s_open) return;
    s_uart.end();
    s_open = false;
}

// A long wait must keep the STM32 heartbeat and the loop watchdog fed.
void wait(uint32_t ms) {
    const uint32_t start = millis();
    while (millis() - start < ms) {
        GatewayStatus::tick();
        feedLoopWDT();
        delay(5);
    }
}

// After boot the module sends unsolicited lines, and the polling "AT" commands
// are answered late. Read and drop everything until the line is quiet, or the
// late "OK" lines would be taken as answers to the next commands.
void settle(uint32_t quiet_ms = 300, uint32_t max_ms = 2000) {
    if (!s_open) return;
    const uint32_t start = millis();
    uint32_t last = start;
    while (millis() - start < max_ms && millis() - last < quiet_ms) {
        if (s_uart.available()) {
            while (s_uart.available()) s_uart.read();
            last = millis();
        }
        GatewayStatus::tick();
        feedLoopWDT();
        delay(5);
    }
}

// Send one AT command and collect the answer until OK / ERROR / timeout.
bool at(const char *cmd, char *out, size_t cap, uint32_t timeout_ms = 1000) {
    out[0] = '\0';
    if (!s_open) return false;
    while (s_uart.available()) s_uart.read();  // drop old unsolicited lines
    s_uart.print(cmd);
    s_uart.print('\r');
    size_t len = 0;
    const uint32_t start = millis();
    while (millis() - start < timeout_ms) {
        while (s_uart.available() && len + 1 < cap) {
            out[len++] = static_cast<char>(s_uart.read());
            out[len] = '\0';
        }
        const int r = finalResult(out);
        if (r != 0) return r == 1;
        GatewayStatus::tick();
        feedLoopWDT();
        delay(2);
    }
    return false;
}

bool alive(uint32_t window_ms) {
    char buf[48];
    const uint32_t start = millis();
    do {
        if (at("AT", buf, sizeof(buf), 400)) return true;
    } while (millis() - start < window_ms);
    return false;
}

// The breakout's PWR pin is a power-enable LEVEL, not a key pulse (found on the
// board: ESP32 in download mode pulls it low and all module LEDs go off). The
// breakout pulls it up to its own supply, about 4.8 V, which the ESP32 pin must
// not see. So it is always driven: high (3.3 V) = module on, low = module off.
void setPower(bool on) {
    pinMode(EC200_PWRKEY_PIN, OUTPUT);
    digitalWrite(EC200_PWRKEY_PIN, on ? HIGH : LOW);
}

// Cut the power for a while and switch it on again: the module boots.
void powerCycle(uint32_t off_ms) {
    setPower(false);
    wait(off_ms);
    setPower(true);
}

// The lines of an answer on one row, without the echo and the final OK.
void compact(const char *resp, char *out, size_t cap) {
    size_t len = 0;
    out[0] = '\0';
    const char *p = resp;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        while (n > 0 && (p[n - 1] == '\r' || p[n - 1] == ' ')) --n;
        const bool echo = n >= 2 && strncmp(p, "AT", 2) == 0;
        const bool ok = n == 2 && strncmp(p, "OK", 2) == 0;
        if (n > 0 && !echo && !ok) {
            if (len > 0 && len + 3 < cap) { out[len++] = ' '; out[len++] = '/'; out[len++] = ' '; }
            if (n > cap - len - 1) n = cap - len - 1;
            memcpy(out + len, p, n);
            len += n;
            out[len] = '\0';
        }
        if (!e) break;
        p = e + 1;
    }
}

const char *lineOrNull(const char *resp, const char *prefix) { return lineAfter(resp, prefix); }

void printReg(const char *label, const char *cmd, const char *prefix) {
    char buf[160];
    if (!at(cmd, buf, sizeof(buf))) {
        Serial.printf("  %-13s: no answer\r\n", label);
        return;
    }
    const int stat = regStat(lineOrNull(buf, prefix));
    Serial.printf("  %-13s: %s (%d)\r\n", label, regText(stat), stat);
}

void moduleSetup() {
    char buf[64];
    settle();
    at("ATE0", buf, sizeof(buf));        // no echo
    at("AT+CMEE=2", buf, sizeof(buf));   // readable error text
}

// One AT command of the background reading. Counts the times the module said nothing.
bool ask(const char *cmd, char *buf, size_t cap) {
    const bool ok = at(cmd, buf, cap, 1000);
    if (buf[0] == '\0') {
        if (s_silent < 255) ++s_silent;
    } else {
        s_silent = 0;
    }
    return ok;
}

void copyLine(char *dst, size_t cap, const char *p) {
    size_t n = 0;
    while (p && *p && *p != '\r' && *p != '\n' && n + 1 < cap) dst[n++] = *p++;
    dst[n] = '\0';
}

// Step 0..7 of a reading cycle. A failed command leaves that value unknown.
void readStep(int step) {
    char buf[320], line[96];
    switch (step) {
    case 0:  // module revision, once
        if (s_info.rev[0]) return;
        if (ask("ATI", buf, sizeof(buf))) copyLine(s_info.rev, sizeof(s_info.rev), lineAfter(buf, "Revision:"));
        return;
    case 1: {  // SIM state
        const bool ok = ask("AT+CPIN?", buf, sizeof(buf));
        const char *p = ok ? lineAfter(buf, "+CPIN:") : nullptr;
        if (p) {
            copyLine(s_info.sim, sizeof(s_info.sim), p);
        } else {
            compact(buf, line, sizeof(line));
            strlcpy(s_info.sim, line, sizeof(s_info.sim));
        }
        return;
    }
    case 2:  // country and network code, once the SIM is ready
        if (s_info.plmn[0] || strcmp(s_info.sim, "READY") != 0) return;
        if (ask("AT+CIMI", buf, sizeof(buf))) {
            compact(buf, line, sizeof(line));
            bool digits = strlen(line) >= 5;
            for (int i = 0; i < 5 && digits; ++i) digits = line[i] >= '0' && line[i] <= '9';
            if (digits) { memcpy(s_info.plmn, line, 5); s_info.plmn[5] = '\0'; }
        }
        return;
    case 3: {  // registration: LTE first, then 3G/2G
        int stat = kNone;
        if (ask("AT+CEREG?", buf, sizeof(buf))) stat = regStat(lineAfter(buf, "+CEREG:"));
        if (!ec200parse::registered(stat) && ask("AT+CGREG?", buf, sizeof(buf))) {
            const int s3 = regStat(lineAfter(buf, "+CGREG:"));
            if (ec200parse::registered(s3) || stat == kNone) stat = s3;
        }
        s_info.reg = stat;
        return;
    }
    case 4: {  // operator
        s_info.op[0] = '\0';
        if (ask("AT+COPS?", buf, sizeof(buf))) quotedAt(lineAfter(buf, "+COPS:"), 0, s_info.op, sizeof(s_info.op));
        return;
    }
    case 5: {  // network type and band
        s_info.tech[0] = s_info.band[0] = '\0';
        if (!ask("AT+QNWINFO", buf, sizeof(buf))) return;
        const char *p = lineAfter(buf, "+QNWINFO:");
        char raw[24];
        if (p && quotedAt(p, 0, raw, sizeof(raw))) {
            strlcpy(s_info.tech, techShort(raw), sizeof(s_info.tech));
            quotedAt(p, 2, s_info.band, sizeof(s_info.band));
        }
        return;
    }
    case 6: {  // signal strength, the basic reading
        s_info.rssi = kNone;
        int v[2];
        if (ask("AT+CSQ", buf, sizeof(buf)) && parseInts(lineAfter(buf, "+CSQ:"), v, 2) >= 1)
            s_info.rssi = csqToDbm(v[0]);
        return;
    }
    case 7: {  // signal quality (LTE: RSRP and RSRQ), and the bars
        Signal sig;
        s_info.rsrp = s_info.rsrq = kNone;
        if (ask("AT+QCSQ", buf, sizeof(buf)) && parseQcsq(lineAfter(buf, "+QCSQ:"), sig)) {
            if (sig.rssi != kNone) s_info.rssi = sig.rssi;
            s_info.rsrp = sig.rsrp;
            s_info.rsrq = sig.rsrq;
        }
        sig.rssi = s_info.rssi;
        sig.rsrp = s_info.rsrp;
        s_info.bars = bars(sig);
        return;
    }
    }
}

void startModule() {
    clearInfo();
    s_fails = 0;
    setPower(true);
    s_state = EC200::State::STARTING;
    s_state_ms = millis();
    s_last_try = 0;
}

// No answer from the module: cut its power, then start it again.
void restartModule() {
    clearInfo();
    setPower(false);
    if (++s_fails >= MAX_FAILS) {
        closeUart();
        s_state = EC200::State::FAILED;
        Serial.println("[EC200] no answer after several restarts; giving up for 10 minutes");
    } else {
        s_state = EC200::State::RESTARTING;
        Serial.printf("[EC200] no answer, power cycle %u of %u\r\n", s_fails, MAX_FAILS);
    }
    s_state_ms = millis();
}

}  // namespace

void EC200::init() {
    clearInfo();
    pinMode(EC200_RESET_PIN, INPUT);
    pinMode(EC200_SLEEP_PIN, OUTPUT);   // DTR low = module may work
    digitalWrite(EC200_SLEEP_PIN, LOW);
}

bool EC200::powerOn() {
    openUart();
    if (alive(1000)) {
        Serial.println("[EC200] already on");
        moduleSetup();
        s_state = State::READY;
        s_step = 0;
        s_cycle_ms = millis();
        s_silent = 0;
        return true;
    }
    Serial.println("[EC200] no answer: PWR low for 3 s, then high ...");
    powerCycle(3000);
    if (alive(20000)) {
        Serial.println("[EC200] module answers after the power cycle");
        moduleSetup();
        s_state = State::READY;
        s_step = 0;
        s_cycle_ms = millis();
        s_silent = 0;
        return true;
    }
    s_state = State::STARTING;  // process() keeps trying
    s_state_ms = millis();
    Serial.println("[EC200] no answer. Check: power LED, jumper JP15, UART wires, antenna and SIM");
    return false;
}

void EC200::powerOff() {
    openUart();  // closed after a boot: the module may be on all the same
    if (!alive(1000)) {
        closeUart();
        setPower(false);
        clearInfo();
        s_state = State::OFF;
        Serial.println("[EC200] module does not answer; PWR pin low (breakout power off)");
        return;
    }
    char buf[96];
    at("AT+QPOWD=1", buf, sizeof(buf), 3000);
    String seen;
    const uint32_t start = millis();
    while (millis() - start < 10000UL) {
        while (s_uart.available()) seen += static_cast<char>(s_uart.read());
        if (seen.indexOf("POWERED DOWN") >= 0) break;
        wait(20);
    }
    if (seen.indexOf("POWERED DOWN") >= 0) {
        Serial.println("[EC200] powered down");
    } else if (alive(500)) {
        Serial.println("[EC200] still answering after QPOWD");
    } else {
        Serial.println("[EC200] no more answers (assumed off)");
    }
    closeUart();
    setPower(false);  // cut the breakout power. LTE ON switches it on again
    clearInfo();
    s_state = State::OFF;
    Serial.println("[EC200] PWR pin low (breakout power off)");
}

void EC200::printStatus() {
    char buf[320], line[200];
    openUart();
    Serial.println("\r\nEC200 STATUS");
    settle();
    if (!at("AT", buf, sizeof(buf), 500)) {
        Serial.println("  module       : no answer (use LTE ON)");
        return;
    }
    if (at("ATI", buf, sizeof(buf))) {
        compact(buf, line, sizeof(line));
        Serial.printf("  module       : %s\r\n", line);
    }
    // "+CPIN: READY" when the SIM is fine; "+CME ERROR: SIM not inserted" and so on otherwise.
    const bool sim_ok = at("AT+CPIN?", buf, sizeof(buf));
    const char *cpin = sim_ok ? lineOrNull(buf, "+CPIN:") : nullptr;
    compact(cpin ? cpin : buf, line, sizeof(line));
    Serial.printf("  SIM          : %s\r\n", line[0] ? line : "no answer");
    if (at("AT+QCCID", buf, sizeof(buf))) {
        const char *p = lineOrNull(buf, "+QCCID:");
        if (p) { compact(p, line, sizeof(line)); Serial.printf("  ICCID        : %s\r\n", line); }
    }
    if (at("AT+CIMI", buf, sizeof(buf))) {
        compact(buf, line, sizeof(line));
        if (strlen(line) >= 5) {
            line[5] = '\0';  // only country and network code, not the subscriber number
            Serial.printf("  MCC+MNC      : %s\r\n", line);
        }
    }
    printReg("LTE reg", "AT+CEREG?", "+CEREG:");
    printReg("3G/2G reg", "AT+CGREG?", "+CGREG:");
    if (at("AT+COPS?", buf, sizeof(buf))) {
        const char *p = lineOrNull(buf, "+COPS:");
        char name[32] = "";
        int v[4];
        int n = parseInts(p, v, 4);
        quotedAt(p, 0, name, sizeof(name));
        if (name[0]) Serial.printf("  operator     : %s (%s)\r\n", name, n >= 3 ? actText(v[2]) : "?");
        else Serial.println("  operator     : none");
    }
    if (at("AT+QNWINFO", buf, sizeof(buf))) {
        const char *p = lineOrNull(buf, "+QNWINFO:");
        char tech[24] = "", band[24] = "";
        if (p && quotedAt(p, 0, tech, sizeof(tech))) {
            quotedAt(p, 2, band, sizeof(band));
            Serial.printf("  network      : %s, %s\r\n", tech, band);
        }
    }
    if (at("AT+CSQ", buf, sizeof(buf))) {
        int v[2];
        if (parseInts(lineOrNull(buf, "+CSQ:"), v, 2) >= 1) {
            const int dbm = csqToDbm(v[0]);
            if (dbm == kNone) Serial.printf("  CSQ          : %d (no signal known)\r\n", v[0]);
            else Serial.printf("  CSQ          : %d = %d dBm\r\n", v[0], dbm);
        }
    }
    if (at("AT+QCSQ", buf, sizeof(buf))) {
        Signal s;
        if (parseQcsq(lineOrNull(buf, "+QCSQ:"), s)) {
            if (s.rsrp != kNone)
                Serial.printf("  signal       : %s RSSI %d, RSRP %d, RSRQ %d dB, SINR raw %d -> %d of 4 bars\r\n",
                              s.mode, s.rssi, s.rsrp, s.rsrq, s.sinr_raw, bars(s));
            else
                Serial.printf("  signal       : %s RSSI %d dBm -> %d of 4 bars\r\n", s.mode, s.rssi, bars(s));
        } else {
            Serial.println("  signal       : no service");
        }
    }
}

void EC200::console(const char *args) {
    while (*args == ' ') ++args;
    if (*args == '\0' || strcasecmp(args, "STATUS") == 0) {
        printStatus();
    } else if (strcasecmp(args, "ON") == 0) {
        if (powerOn()) printStatus();
    } else if (strcasecmp(args, "OFF") == 0) {
        powerOff();
    } else if (strncasecmp(args, "AT ", 3) == 0) {
        openUart();
        char buf[768];
        const bool ok = at(args + 3, buf, sizeof(buf), 10000);
        Serial.printf("%s\r\n-> %s\r\n", buf, ok ? "OK" : "ERROR or no answer");
    } else if (strncasecmp(args, "PWR ", 4) == 0 && (args[4] == 'H' || args[4] == 'h' || args[4] == 'L' || args[4] == 'l')) {
        const bool high = (args[4] == 'H' || args[4] == 'h');
        uint32_t ms = (uint32_t)atoi(args + 5);  // optional: LTE PWR L 5000
        if (ms < 100U || ms > 20000U) ms = 3000U;
        if (high) {
            Serial.println("[EC200] PWR pin high (module on)");
            setPower(true);
        } else {
            Serial.printf("[EC200] PWR pin low for %lu ms, then high\r\n", (unsigned long)ms);
            powerCycle(ms);
        }
    } else if (strncasecmp(args, "RST", 3) == 0 && (args[3] == '\0' || args[3] == ' ')) {
        uint32_t ms = (uint32_t)atoi(args + 3);  // optional: LTE RST 1000
        if (ms < 50U || ms > 10000U) ms = 500U;
        // The pin reads 0 V when idle (measured), so the breakout resets on HIGH.
        Serial.printf("[EC200] RESET pulse (high, %lu ms)\r\n", (unsigned long)ms);
        pinMode(EC200_RESET_PIN, OUTPUT);
        digitalWrite(EC200_RESET_PIN, HIGH);
        wait(ms);
        digitalWrite(EC200_RESET_PIN, LOW);
        pinMode(EC200_RESET_PIN, INPUT);
    } else {
        Serial.println("LTE commands: LTE (status), LTE ON, LTE OFF, LTE AT <command>, "
                       "LTE PWR H | LTE PWR L [ms], LTE RST [ms]");
    }
}

void EC200::begin(uint8_t link_mode) {
    if (link_mode != 0) {
        startModule();
    } else {
        setPower(false);  // Wi-Fi only: the module stays off
        s_state = State::OFF;
    }
}

void EC200::setLinkMode(uint8_t link_mode) {
    if (link_mode != 0) {
        if (s_state == State::OFF || s_state == State::FAILED) startModule();
    } else if (s_state != State::OFF) {
        powerOff();
    } else {
        setPower(false);
    }
}

void EC200::process() {
    const uint32_t now = millis();
    switch (s_state) {
    case State::OFF:
        return;
    case State::FAILED:
        if (now - s_state_ms >= RETRY_AFTER_FAIL_MS) startModule();
        return;
    case State::RESTARTING:
        if (now - s_state_ms >= CYCLE_LOW_MS) {
            setPower(true);
            s_state = State::STARTING;
            s_state_ms = now;
            s_last_try = now;
        }
        return;
    case State::STARTING: {
        if (now - s_last_try < 1000UL) return;
        s_last_try = now;
        openUart();
        char buf[48];
        if (at("AT", buf, sizeof(buf), 150)) {
            settle();
            moduleSetup();
            s_state = State::READY;
            s_step = 0;
            s_cycle_ms = now;
            s_silent = 0;
            Serial.println("[EC200] module is up");
        } else if (now - s_state_ms > BOOT_TIMEOUT_MS) {
            restartModule();
        }
        return;
    }
    case State::READY:
        if (s_step < 0) {
            const uint32_t period = ec200parse::registered(s_info.reg) ? POLL_OK_MS : POLL_SEARCH_MS;
            if (now - s_cycle_ms < period) return;
            s_step = 0;
            s_cycle_ms = now;
        }
        readStep(s_step++);
        if (s_silent >= 4) {
            restartModule();
            s_step = -1;
            return;
        }
        if (s_step >= STEPS) {
            s_step = -1;
            s_info.updated_ms = now | 1U;
        }
        return;
    }
}

EC200::State EC200::state() { return s_state; }

const char *EC200::stateName(State s) {
    switch (s) {
    case State::OFF:        return "off";
    case State::STARTING:   return "starting";
    case State::READY:      return "ready";
    case State::RESTARTING: return "restarting";
    case State::FAILED:     return "failed";
    }
    return "?";
}

const EC200::Info &EC200::info() { return s_info; }

bool EC200::registered() { return s_state == State::READY && ec200parse::registered(s_info.reg); }
