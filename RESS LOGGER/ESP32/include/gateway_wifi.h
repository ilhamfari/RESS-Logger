#pragma once

#include <Arduino.h>
#include "nvs_config.h"

class GatewayWiFi {
public:
    static void init(const SystemConfig &cfg);
    static void process();

    // Starts an asynchronous scan. If a station connection is in progress it
    // is paused first so the single WiFi radio can keep serving the AP.
    static bool requestScan();
    static int16_t scanComplete();
    static void deleteScanResults();

    // Switch the connection to the router on or off at once. The setup access
    // point stays on, so the web page can always be reached over it.
    static void setStationEnabled(bool enabled);
    // New SSID or password stored: leave the router and connect again with them (setup AP stays on).
    static void reconnect();
    // Same, and stores it: NVS, a new settings revision and the backup in the STM32.
    static bool switchStation(SystemConfig &cfg, bool enabled);
    static bool stationEnabled();
    static bool isConnected();
    static bool isConnecting();
    static bool isAccessPointStarted();
    static void setSuspended(bool suspended);

private:
    GatewayWiFi() = delete;
};
