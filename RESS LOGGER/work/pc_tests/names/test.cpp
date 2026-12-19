/* Host name and setup Wi-Fi name from the board ID (device_name.cpp). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "device_name.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

int main() {
    DeviceName::init("RB261107RFT001");
    CHECK(strcmp(DeviceName::host(), "ress-rb261107rft001") == 0);
    CHECK(strcmp(DeviceName::apSsid(), "RESS_RB261107RFT001") == 0 && strlen(DeviceName::apSsid()) == 19);

    DeviceName::init("My Board_#2 ");                     /* spaces and symbols: '-' in the host name, '_' in the Wi-Fi name */
    CHECK(strcmp(DeviceName::host(), "ress-my-board-2") == 0);
    CHECK(strcmp(DeviceName::apSsid(), "RESS_My_Board_#2_") == 0);

    DeviceName::init("---");                              /* nothing usable left */
    CHECK(strcmp(DeviceName::host(), "ress-gateway") == 0);

    DeviceName::init("");
    CHECK(strcmp(DeviceName::host(), "ress-gateway") == 0 && strcmp(DeviceName::apSsid(), "RESS_GATEWAY_AP") == 0);
    DeviceName::init(nullptr);
    CHECK(strcmp(DeviceName::host(), "ress-gateway") == 0);

    char longid[40];                                      /* the longest board ID the page takes: 31 characters */
    memset(longid, 'A', 31); longid[31] = 0;
    DeviceName::init(longid);
    CHECK(strlen(DeviceName::apSsid()) == 32 && strlen(DeviceName::host()) == 5 + 31);
    printf("device names ok\n");
    return 0;
}
