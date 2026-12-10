#pragma once

#include <Arduino.h>
#include "nvs_config.h"
#include "modbus_config.h"

typedef void (*WebRelayToggleCallback)(uint8_t channel, uint8_t state);
typedef void (*WebGoodWeToggleCallback)(bool enabled);

class WebServerManager {
public:
    static void init(SystemConfig &cfg, ModbusSystemConfig &modbusCfg);
    static void process();
    static void setOnRelayToggle(WebRelayToggleCallback cb);
    static void setOnGoodWeToggle(WebGoodWeToggleCallback cb);

private:
    static void handleRoot();
    static void handleSettings();
    static void handleSaveSettings();
    static void handleRelayToggle();
    static void handleGoodWeToggle();
    static void handleRestart();
    static void handleNotFound();
    static void handleApiStatus();
    static void handleWifiScan();
    static void handleNtpSync();
    static void handleModbusPage();
    static void handleSaveModbus();
    static void handleUpdatePage();
    static void handleOtaUploadComplete();
    static void handleOtaUploadData();
    static void handleOtaStatus();
};
