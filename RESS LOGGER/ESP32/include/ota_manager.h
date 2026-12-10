#pragma once

#include <Arduino.h>

#include "nvs_config.h"

enum class OTAState : uint8_t {
    IDLE,
    CHECKING,
    DOWNLOADING,
    UPLOADING,
    VERIFYING,
    REBOOT_PENDING,
    FAILED,
};

class OTAManager {
public:
    static void init(SystemConfig &cfg);
    static void process();

    static bool requestRemoteUpdate(const String &request_id);

    static bool beginLocalUpload(const String &filename);
    static bool writeLocalUpload(uint8_t *data, size_t length);
    static bool finishLocalUpload();
    static void abortLocalUpload(const char *reason);

    static bool isBusy();
    static OTAState state();
    static const char *stateText();
    static size_t progress();
    static size_t total();
    static const String &lastError();

    // MQTTManager publishes queued OTA results on the board command topic.
    static bool peekMqttMessage(String &message);
    static void acknowledgeMqttMessage();

private:
    OTAManager() = delete;
};
