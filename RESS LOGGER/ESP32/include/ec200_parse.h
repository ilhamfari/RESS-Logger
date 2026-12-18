#pragma once

// Reading the answers of the Quectel EC200 (AT commands). No Arduino code in
// here, so the same file can be compiled and tested on a PC.

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace ec200parse {

constexpr int kNone = -32768;  // "no value" for dBm and dB numbers

// 0 = answer not finished, 1 = "OK", 2 = ERROR / +CME ERROR / +CMS ERROR.
inline int finalResult(const char *buf) {
    const char *p = buf;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        while (n > 0 && p[n - 1] == '\r') --n;
        if (n == 2 && p[0] == 'O' && p[1] == 'K') return 1;
        if ((n >= 5 && strncmp(p, "ERROR", 5) == 0) || (n >= 10 && strncmp(p, "+CME ERROR", 10) == 0) ||
            (n >= 10 && strncmp(p, "+CMS ERROR", 10) == 0))
            return 2;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

// The text after "prefix" (and spaces) on the first line that starts with it.
inline const char *lineAfter(const char *buf, const char *prefix) {
    const size_t pl = strlen(prefix);
    const char *p = buf;
    while (*p) {
        while (*p == '\r' || *p == '\n') ++p;
        if (strncmp(p, prefix, pl) == 0) {
            p += pl;
            while (*p == ' ') ++p;
            return p;
        }
        const char *e = strchr(p, '\n');
        if (!e) break;
        p = e + 1;
    }
    return nullptr;
}

// Whole numbers of one line, comma separated. Quoted text is skipped.
inline int parseInts(const char *p, int *out, int max) {
    int n = 0;
    while (p && *p && *p != '\r' && *p != '\n' && n < max) {
        while (*p == ' ' || *p == ',') ++p;
        if (*p == '"') {
            ++p;
            while (*p && *p != '"') ++p;
            if (*p == '"') ++p;
            continue;
        }
        char *end = nullptr;
        const long v = strtol(p, &end, 10);
        if (end == p) break;
        out[n++] = (int)v;
        p = end;
    }
    return n;
}

// The index-th quoted text of one line (0 = first). False if there is none.
inline bool quotedAt(const char *p, int index, char *out, size_t cap) {
    int seen = 0;
    while (p && *p && *p != '\r' && *p != '\n') {
        if (*p == '"') {
            ++p;
            const char *start = p;
            while (*p && *p != '"' && *p != '\r' && *p != '\n') ++p;
            if (seen == index) {
                size_t n = (size_t)(p - start);
                if (n >= cap) n = cap - 1;
                memcpy(out, start, n);
                out[n] = '\0';
                return true;
            }
            ++seen;
            if (*p == '"') ++p;
        } else {
            ++p;
        }
    }
    if (cap > 0) out[0] = '\0';
    return false;
}

// +CSQ: <0..31 or 99>,<ber>  ->  dBm, or kNone when unknown.
inline int csqToDbm(int index) {
    return (index >= 0 && index <= 31) ? -113 + 2 * index : kNone;
}

struct Signal {
    char mode[12];  // "LTE", "WCDMA", "GSM", "NOSERVICE", "" when unknown
    int rssi;       // dBm
    int rsrp;       // dBm (LTE only)
    int rsrq;       // dB (LTE only)
    int sinr_raw;   // as the module reports it (LTE only)
};

// +QCSQ: "LTE",<rssi>,<rsrp>,<sinr>,<rsrq>   or   "GSM",<rssi>   or "WCDMA",<rssi>,<rscp>,<ecio>
inline bool parseQcsq(const char *line, Signal &s) {
    s.mode[0] = '\0';
    s.rssi = s.rsrp = s.rsrq = s.sinr_raw = kNone;
    if (!line) return false;
    quotedAt(line, 0, s.mode, sizeof(s.mode));
    int v[6];
    const int n = parseInts(line, v, 6);
    // The EC200U gives the RSSI as 65 for -65 dBm. A real dBm value is never positive.
    if (n >= 1 && v[0] > 0) v[0] = -v[0];
    if (strcmp(s.mode, "LTE") == 0) {
        if (n >= 1) s.rssi = v[0];
        if (n >= 2) s.rsrp = v[1];
        if (n >= 3) s.sinr_raw = v[2];
        if (n >= 4) s.rsrq = v[3];
        return n >= 2;
    }
    if (s.mode[0] != '\0' && strcmp(s.mode, "NOSERVICE") != 0 && n >= 1) {
        s.rssi = v[0];
        return true;
    }
    return false;
}

// 0 to 4 bars. LTE uses RSRP, the others use the signal strength.
inline int bars(const Signal &s) {
    if (s.rsrp != kNone) {
        if (s.rsrp >= -85) return 4;
        if (s.rsrp >= -95) return 3;
        if (s.rsrp >= -105) return 2;
        if (s.rsrp >= -115) return 1;
        return 0;
    }
    if (s.rssi != kNone) {
        if (s.rssi >= -70) return 4;
        if (s.rssi >= -85) return 3;
        if (s.rssi >= -100) return 2;
        if (s.rssi >= -109) return 1;
    }
    return 0;
}

// +CREG / +CGREG / +CEREG: <n>,<stat>[,...] (answer to the "?" query), or only <stat>.
inline int regStat(const char *line) {
    int v[4];
    const int n = parseInts(line, v, 4);
    if (n >= 2) return v[1];
    if (n == 1) return v[0];
    return kNone;
}

inline bool registered(int stat) { return stat == 1 || stat == 5; }

inline const char *regText(int stat) {
    switch (stat) {
    case 0: return "not registered, not searching";
    case 1: return "registered (home)";
    case 2: return "searching";
    case 3: return "denied";
    case 4: return "unknown";
    case 5: return "registered (roaming)";
    default: return "no answer";
    }
}

// Access technology of +COPS: 0 GSM ... 7 LTE.
inline const char *actText(int act) {
    switch (act) {
    case 0: case 1: case 3: return "2G";
    case 2: case 4: case 5: case 6: return "3G";
    case 7: return "LTE";
    default: return "?";
    }
}

// "FDD LTE", "TDD LTE", "WCDMA", "GSM" ... of +QNWINFO -> LTE, 3G, 2G or "".
inline const char *techShort(const char *t) {
    if (strstr(t, "LTE")) return "LTE";
    if (strstr(t, "WCDMA") || strstr(t, "HSPA") || strstr(t, "UMTS") || strstr(t, "SCDMA")) return "3G";
    if (strstr(t, "GSM") || strstr(t, "EDGE") || strstr(t, "GPRS")) return "2G";
    return "";
}

}  // namespace ec200parse
