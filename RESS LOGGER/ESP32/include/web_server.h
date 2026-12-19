#pragma once

#include <Arduino.h>
#include "nvs_config.h"
#include "modbus_config.h"
#include "io_config.h"

typedef void (*WebRelayToggleCallback)(uint8_t channel, uint8_t state);

class WebServerManager {
public:
    static void init(SystemConfig &cfg, ModbusSystemConfig &modbusCfg, IoSystemConfig &ioCfg);
    static void process();
    static void setOnRelayToggle(WebRelayToggleCallback cb);

private:
    static void handleApp();
    static void handleApiConfig();
    static void handleApiModbus();
    static void handleApiTemplate();
    static void handleApiTemplates();
    static void handleApiTemplateFile();
    static void handleSaveTemplate();
    static void handleDeleteTemplate();
    static void handleSaveSettings();
    static void handleSaveLte();
    static void handleSaveWifiSwitch();
    static void handleApiEthernet();
    static void handleSaveEthEsp();
    static void handleSaveLink4g();
    static void handleSaveWifi();
    static void handleSaveLinkOrder();
    static void handleSaveEthernet();
    static void handleRelayToggle();
    static void handleRestart();
    static void handleNotFound();
    static void handleApiStatus();
    static void handleWifiScan();
    static void handleNtpSync();
    static void handleSaveModbus();
    static void handleModbusTest();
    static void handleApiIo();
    static void handleSaveIo();
    static void handleIoCounter();
    static void handleOtaUploadComplete();
    static void handleOtaUploadData();
    static void handleOtaStatus();
};
