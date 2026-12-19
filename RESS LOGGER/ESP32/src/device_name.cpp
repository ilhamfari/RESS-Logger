#include "device_name.h"

#include <ctype.h>
#include <string.h>

namespace DeviceName {
namespace {

char s_host[40] = "ress-gateway";
char s_ap[33] = "RESS_GATEWAY_AP";

}  // namespace

void init(const char *board_id) {
    if (board_id == nullptr || board_id[0] == '\0') {
        strcpy(s_host, "ress-gateway");
        strcpy(s_ap, "RESS_GATEWAY_AP");
        return;
    }
    // Host name: ress-<id>, a-z 0-9 and '-' only (no double or trailing '-').
    size_t n = 5;
    memcpy(s_host, "ress-", 5);
    for (const char *p = board_id; *p != '\0' && n < sizeof(s_host) - 1; ++p) {
        const char c = static_cast<char>(tolower(static_cast<unsigned char>(*p)));
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) s_host[n++] = c;
        else if (s_host[n - 1] != '-') s_host[n++] = '-';
    }
    while (n > 5 && s_host[n - 1] == '-') --n;
    if (n == 5) { strcpy(s_host, "ress-gateway"); n = strlen(s_host); }
    s_host[n] = '\0';
    // Setup Wi-Fi name: RESS_<id>, printable characters only, at most 32.
    n = 5;
    memcpy(s_ap, "RESS_", 5);
    for (const char *p = board_id; *p != '\0' && n < 32; ++p)
        s_ap[n++] = (*p >= 33 && *p <= 126) ? *p : '_';
    s_ap[n] = '\0';
}

const char *host() { return s_host; }
const char *apSsid() { return s_ap; }

}  // namespace DeviceName
