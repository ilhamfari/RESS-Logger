#pragma once

/* The names that tell one gateway from another when there are several on a network. Both come from the
 * board ID (Settings), set at start-up; saving a new board ID restarts the ESP32.
 *   host()   "ress-<boardid>" in lower case, letters, digits and '-': the web page is http://<host>.local
 *   apSsid() "RESS_<boardid>": the name of the setup Wi-Fi (32 characters at most)
 * An empty board ID gives "ress-gateway" and "RESS_GATEWAY_AP". */
namespace DeviceName {

void init(const char *board_id);
const char *host();
const char *apSsid();

}  // namespace DeviceName
