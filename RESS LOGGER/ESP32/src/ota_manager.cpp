#include "ota_manager.h"
#include "gateway_status.h"
#include "net_link.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <mbedtls/sha256.h>
#include <time.h>

#include "config.h"
#include "gateway_wifi.h"
#include "ntp_time.h"

extern const uint8_t ota_crt_bundle_start[]
    asm("_binary_data_cert_x509_crt_bundle_start");

namespace {

constexpr uint32_t REMOTE_START_DELAY_MS = 1500UL;
constexpr uint32_t REBOOT_DELAY_MS = 2500UL;
constexpr uint32_t STREAM_STALL_TIMEOUT_MS = 20000UL;
constexpr size_t MAX_MANIFEST_BYTES = 8192U;
constexpr size_t DOWNLOAD_BUFFER_BYTES = 4096U;

SystemConfig *s_cfg = nullptr;
OTAState s_state = OTAState::IDLE;
size_t s_progress = 0;
size_t s_total = 0;
uint32_t s_action_at_ms = 0;
String s_last_error;
String s_request_id;
String s_mqtt_message;
bool s_boot_record_pending = false;
uint8_t s_download_buffer[DOWNLOAD_BUFFER_BYTES];

bool deadlineReached(uint32_t now, uint32_t deadline) {
    return static_cast<int32_t>(now - deadline) >= 0;
}

void setState(OTAState state) {
    s_state = state;
    Serial.printf("[OTA] State: %s\r\n", OTAManager::stateText());
}

String formatUtc(uint32_t epoch) {
    if (epoch < MIN_VALID_EPOCH) return "unknown";
    time_t raw = static_cast<time_t>(epoch);
    struct tm value;
    gmtime_r(&raw, &value);
    char buffer[32];
    strftime(buffer, sizeof(buffer), "%y/%m/%d %H:%M UTC", &value);
    return String(buffer);
}

void queueFailureMessage(const String &reason) {
    if (!s_cfg) return;
    s_mqtt_message = "FW update failed for " + String(s_cfg->board_id) +
                     "\nversion: " FIRMWARE_VERSION "\nreason: " + reason;
}

void failUpdate(const String &reason, bool publish_mqtt = true) {
    if (Update.isRunning()) Update.abort();
    s_last_error = reason;
    setState(OTAState::FAILED);
    GatewayWiFi::setSuspended(false);
    Serial.printf("[OTA] Failed: %s\r\n", reason.c_str());
    if (publish_mqtt) queueFailureMessage(reason);
}

void savePendingBootRecord(const String &target_version) {
    Preferences prefs;
    prefs.begin("ress_ota", false);
    prefs.putBool("pending", true);
    prefs.putString("target", target_version);
    prefs.putString("request", s_request_id);
    prefs.putULong("epoch", NTPTimeManager::getEpochSeconds());
    prefs.end();
}

void loadPendingBootRecord() {
    Preferences prefs;
    prefs.begin("ress_ota", false);
    if (!prefs.getBool("pending", false)) {
        prefs.end();
        return;
    }

    String target = prefs.getString("target", "unknown");
    uint32_t epoch = prefs.getULong("epoch", 0);
    prefs.end();

    bool version_ok = (target == "unknown" || target == FIRMWARE_VERSION);
    if (version_ok) {
        s_mqtt_message = "FW update for " + String(s_cfg->board_id) +
                         "\nversion: " FIRMWARE_VERSION +
                         "\ndate updated: " + formatUtc(epoch);
    } else {
        s_mqtt_message = "FW update failed for " + String(s_cfg->board_id) +
                         "\nversion: " FIRMWARE_VERSION +
                         "\nreason: expected version " + target + " did not boot";
    }
    s_boot_record_pending = true;
}

int compareVersion(const String &left, const String &right) {
    const char *a = left.c_str();
    const char *b = right.c_str();
    if (*a == 'v' || *a == 'V') ++a;
    if (*b == 'v' || *b == 'V') ++b;

    for (uint8_t part = 0; part < 4; ++part) {
        char *a_end = nullptr;
        char *b_end = nullptr;
        unsigned long av = strtoul(a, &a_end, 10);
        unsigned long bv = strtoul(b, &b_end, 10);
        if (a_end == a || b_end == b) return left.compareTo(right);
        a = a_end;
        b = b_end;
        if (av < bv) return -1;
        if (av > bv) return 1;
        if (*a == '.') ++a;
        if (*b == '.') ++b;
        if (*a == '\0' && *b == '\0') return 0;
    }
    return left.compareTo(right);
}

bool isHexSha256(const String &value) {
    if (value.length() != 64U) return false;
    for (size_t i = 0; i < value.length(); ++i) {
        if (!isxdigit(static_cast<unsigned char>(value[i]))) return false;
    }
    return true;
}

String digestToHex(const uint8_t digest[32]) {
    static const char HEX_DIGITS[] = "0123456789abcdef";
    char output[65];
    for (size_t i = 0; i < 32; ++i) {
        output[i * 2] = HEX_DIGITS[digest[i] >> 4];
        output[i * 2 + 1] = HEX_DIGITS[digest[i] & 0x0F];
    }
    output[64] = '\0';
    return String(output);
}

void configureHttp(HTTPClient &http) {
    http.setConnectTimeout(10000);
    http.setTimeout(15000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setRedirectLimit(5);
    http.setUserAgent(String("RESS-Logger/") + FIRMWARE_VERSION);
}

bool getHttps(const String &url, WiFiClientSecure &client, HTTPClient &http,
              int &status_code) {
    if (!url.startsWith("https://")) {
        s_last_error = "only HTTPS URLs are allowed";
        return false;
    }
    client.setCACertBundle(ota_crt_bundle_start);
    client.setHandshakeTimeout(15);
    configureHttp(http);
    if (!http.begin(client, url)) {
        s_last_error = "unable to initialize HTTPS client";
        return false;
    }
    status_code = http.GET();
    if (status_code != HTTP_CODE_OK) {
        s_last_error = "HTTP GET returned " + String(status_code);
        return false;
    }
    return true;
}

void queueOlderVersionMessage(const String &remote_version) {
    s_mqtt_message = "FW update skipped for " + String(s_cfg->board_id) +
                     "\nversion: " FIRMWARE_VERSION +
                     "\nremote version: " + remote_version +
                     "\nreason: remote version is older than installed version";
}

void executeRemoteUpdate() {
    if (!s_cfg || !NetLink::online()) {
        failUpdate("no network (neither Wi-Fi nor Ethernet)");
        return;
    }

    GatewayWiFi::setSuspended(true);
    setState(OTAState::CHECKING);
    s_progress = 0;
    s_total = 0;

    WiFiClientSecure manifest_client;
    HTTPClient manifest_http;
    int status_code = 0;
    if (!getHttps(s_cfg->ota_manifest_url, manifest_client, manifest_http, status_code)) {
        manifest_http.end();
        failUpdate(s_last_error);
        return;
    }

    int manifest_length = manifest_http.getSize();
    if (manifest_length > static_cast<int>(MAX_MANIFEST_BYTES)) {
        manifest_http.end();
        failUpdate("manifest is too large");
        return;
    }

    String manifest = manifest_http.getString();
    manifest_http.end();
    if (manifest.length() == 0 || manifest.length() > MAX_MANIFEST_BYTES) {
        failUpdate("manifest is empty or too large");
        return;
    }

    JsonDocument doc;
    DeserializationError json_error = deserializeJson(doc, manifest);
    if (json_error) {
        failUpdate(String("invalid manifest JSON: ") + json_error.c_str());
        return;
    }

    String product = doc["product"] | "";
    String target_version = doc["version"] | "";
    String firmware_url = doc["url"] | "";
    String expected_sha = doc["sha256"] | "";
    uint32_t expected_size = doc["size"] | 0U;
    expected_sha.toLowerCase();

    if (product != OTA_PRODUCT_ID) {
        failUpdate("manifest product does not match this gateway");
        return;
    }
    if (target_version.length() == 0 || firmware_url.length() == 0 ||
        expected_size == 0 || !isHexSha256(expected_sha)) {
        failUpdate("manifest is missing version, URL, size, or SHA-256");
        return;
    }
    if (!firmware_url.startsWith("https://")) {
        failUpdate("firmware URL must use HTTPS");
        return;
    }
    // Reinstalling the same version is intentionally supported for
    // development. Only an explicit downgrade is rejected.
    if (compareVersion(target_version, FIRMWARE_VERSION) < 0) {
        queueOlderVersionMessage(target_version);
        s_last_error = "remote version is older than installed version";
        setState(OTAState::IDLE);
        GatewayWiFi::setSuspended(false);
        return;
    }

    setState(OTAState::DOWNLOADING);
    s_total = expected_size;

    WiFiClientSecure firmware_client;
    HTTPClient firmware_http;
    if (!getHttps(firmware_url, firmware_client, firmware_http, status_code)) {
        firmware_http.end();
        failUpdate(s_last_error);
        return;
    }

    int content_length = firmware_http.getSize();
    if (content_length > 0 && static_cast<uint32_t>(content_length) != expected_size) {
        firmware_http.end();
        failUpdate("firmware Content-Length does not match manifest");
        return;
    }

    if (!Update.begin(expected_size, U_FLASH)) {
        String reason = String("Update.begin failed: ") + Update.errorString();
        firmware_http.end();
        failUpdate(reason);
        return;
    }

    mbedtls_sha256_context sha_context;
    mbedtls_sha256_init(&sha_context);
    mbedtls_sha256_starts_ret(&sha_context, 0);

    WiFiClient *stream = firmware_http.getStreamPtr();
    uint32_t last_data_ms = millis();
    bool stream_ok = true;

    while (s_progress < expected_size) {
        feedLoopWDT();
        GatewayStatus::tick();
        int available = stream->available();
        if (available > 0) {
            size_t remaining = expected_size - s_progress;
            size_t request = min(static_cast<size_t>(available),
                                 min(remaining, sizeof(s_download_buffer)));
            int received = stream->read(s_download_buffer, request);
            if (received <= 0) continue;

            mbedtls_sha256_update_ret(&sha_context, s_download_buffer, received);
            size_t written = Update.write(s_download_buffer, received);
            if (written != static_cast<size_t>(received)) {
                stream_ok = false;
                s_last_error = String("flash write failed: ") + Update.errorString();
                break;
            }
            s_progress += written;
            last_data_ms = millis();
            if ((s_progress % (64U * 1024U)) < written) {
                Serial.printf("[OTA] Downloaded %u/%u bytes\r\n",
                              static_cast<unsigned>(s_progress),
                              static_cast<unsigned>(s_total));
            }
        } else {
            if ((!firmware_http.connected() && stream->available() == 0) ||
                millis() - last_data_ms >= STREAM_STALL_TIMEOUT_MS) {
                stream_ok = false;
                s_last_error = "firmware download was interrupted";
                break;
            }
            delay(2);
        }
    }

    uint8_t digest[32];
    mbedtls_sha256_finish_ret(&sha_context, digest);
    mbedtls_sha256_free(&sha_context);
    firmware_http.end();

    if (!stream_ok || s_progress != expected_size) {
        failUpdate(s_last_error.length() ? s_last_error : "incomplete firmware download");
        return;
    }

    setState(OTAState::VERIFYING);
    String actual_sha = digestToHex(digest);
    if (actual_sha != expected_sha) {
        failUpdate("SHA-256 verification failed");
        return;
    }

    if (!Update.end()) {
        failUpdate(String("Update.end failed: ") + Update.errorString());
        return;
    }

    savePendingBootRecord(target_version);
    setState(OTAState::REBOOT_PENDING);
    s_action_at_ms = millis() + REBOOT_DELAY_MS;
    Serial.printf("[OTA] Firmware %s verified; reboot scheduled\r\n",
                  target_version.c_str());
}

} // namespace

void OTAManager::init(SystemConfig &cfg) {
    s_cfg = &cfg;
    s_state = OTAState::IDLE;
    s_progress = 0;
    s_total = 0;
    s_last_error = "";
    loadPendingBootRecord();
}

void OTAManager::process() {
    uint32_t now = millis();
    if (s_state == OTAState::CHECKING && deadlineReached(now, s_action_at_ms)) {
        executeRemoteUpdate();
    } else if (s_state == OTAState::REBOOT_PENDING && deadlineReached(now, s_action_at_ms)) {
        Serial.println("[OTA] Rebooting into updated firmware...");
        delay(50);
        ESP.restart();
    }
}

bool OTAManager::requestRemoteUpdate(const String &request_id) {
    if (isBusy()) {
        s_last_error = "another OTA operation is already active";
        return false;
    }
    if (!s_cfg || s_cfg->ota_manifest_url[0] == '\0') {
        s_last_error = "OTA manifest URL is not configured";
        return false;
    }
    if (!String(s_cfg->ota_manifest_url).startsWith("https://")) {
        s_last_error = "OTA manifest URL must use HTTPS";
        return false;
    }

    if (request_id.length() > 0) {
        Preferences prefs;
        prefs.begin("ress_ota", false);
        String previous = prefs.getString("last_request", "");
        if (previous == request_id) {
            prefs.end();
            s_last_error = "duplicate requestId ignored";
            return false;
        }
        prefs.putString("last_request", request_id.substring(0, 96));
        prefs.end();
    }

    s_request_id = request_id;
    s_last_error = "";
    s_progress = 0;
    s_total = 0;
    setState(OTAState::CHECKING);
    s_action_at_ms = millis() + REMOTE_START_DELAY_MS;
    return true;
}

bool OTAManager::beginLocalUpload(const String &filename) {
    if (isBusy()) {
        s_last_error = "another OTA operation is already active";
        return false;
    }
    if (!filename.endsWith(".bin")) {
        s_last_error = "firmware filename must end with .bin";
        return false;
    }

    GatewayWiFi::setSuspended(true);
    s_last_error = "";
    s_progress = 0;
    s_total = 0;
    s_request_id = "web-upload";
    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
        failUpdate(String("Update.begin failed: ") + Update.errorString(), false);
        return false;
    }
    setState(OTAState::UPLOADING);
    return true;
}

bool OTAManager::writeLocalUpload(uint8_t *data, size_t length) {
    if (s_state != OTAState::UPLOADING || !Update.isRunning()) return false;
    feedLoopWDT();
    GatewayStatus::tick();
    size_t written = Update.write(data, length);
    s_progress += written;
    s_total = s_progress;
    if (written != length) {
        failUpdate(String("flash write failed: ") + Update.errorString(), false);
        return false;
    }
    return true;
}

bool OTAManager::finishLocalUpload() {
    if (s_state != OTAState::UPLOADING || !Update.isRunning()) {
        s_last_error = "no local upload is active";
        return false;
    }
    setState(OTAState::VERIFYING);
    if (!Update.end(true)) {
        failUpdate(String("Update.end failed: ") + Update.errorString(), false);
        return false;
    }

    savePendingBootRecord("unknown");
    setState(OTAState::REBOOT_PENDING);
    s_action_at_ms = millis() + REBOOT_DELAY_MS;
    return true;
}

void OTAManager::abortLocalUpload(const char *reason) {
    failUpdate(reason ? reason : "upload aborted", false);
}

bool OTAManager::isBusy() {
    return s_state == OTAState::CHECKING ||
           s_state == OTAState::DOWNLOADING ||
           s_state == OTAState::UPLOADING ||
           s_state == OTAState::VERIFYING ||
           s_state == OTAState::REBOOT_PENDING;
}

OTAState OTAManager::state() { return s_state; }

const char *OTAManager::stateText() {
    switch (s_state) {
    case OTAState::IDLE: return "idle";
    case OTAState::CHECKING: return "checking";
    case OTAState::DOWNLOADING: return "downloading";
    case OTAState::UPLOADING: return "uploading";
    case OTAState::VERIFYING: return "verifying";
    case OTAState::REBOOT_PENDING: return "reboot_pending";
    case OTAState::FAILED: return "failed";
    }
    return "unknown";
}

size_t OTAManager::progress() { return s_progress; }
size_t OTAManager::total() { return s_total; }
const String &OTAManager::lastError() { return s_last_error; }

bool OTAManager::peekMqttMessage(String &message) {
    if (s_mqtt_message.length() == 0) return false;
    message = s_mqtt_message;
    return true;
}

void OTAManager::acknowledgeMqttMessage() {
    s_mqtt_message = "";
    if (!s_boot_record_pending) return;

    Preferences prefs;
    prefs.begin("ress_ota", false);
    prefs.putBool("pending", false);
    prefs.end();
    s_boot_record_pending = false;
}
