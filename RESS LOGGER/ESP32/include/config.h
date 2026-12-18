#pragma once

#include <Arduino.h>

// Firmware & Contract Information
#define FIRMWARE_VERSION       "0.1.0"
#define CONTRACT_VERSION       3

// Hardware UART Pins for STM32 Link (From PCB Schematic)
// STM32 PD8 (USART3 TX) connects to ESP32 Pin 11 (GPIO 18)
// STM32 PD9 (USART3 RX) connects to ESP32 Pin 10 (GPIO 17)
#define STM32_UART_NUM         1
#define STM32_RX_PIN           18
#define STM32_TX_PIN           17
#define STM32_BAUD_RATE        460800   // RESS_ESP_BAUD on the STM32

// Indicator Pins (From PCB Schematic)
#define LED_PIN                21
// (The old buzzer pin GPIO15 is the EC200 TX pin now.)

// EC200 4G module on header J14. ESP32 TX goes to the module MRX pin, RX comes from MTX.
#define EC200_UART_NUM         2
#define EC200_TX_PIN           15
#define EC200_RX_PIN           16
#define EC200_PWRKEY_PIN       45       // breakout power enable: high = on, low = off. Always driven (the breakout pulls it up to ~4.8 V)
#define EC200_RESET_PIN        46       // reads 0 V idle (measured): reset is probably active HIGH; ESP32 strapping pin
#define EC200_SLEEP_PIN        47
#define EC200_BAUD             115200

// 128x64 SSD1306 OLED on the ESP32-S3 I2C bus.  Change these values here if
// the PCB routes the display differently or uses another I2C address.
#define OLED_SDA_PIN           8
#define OLED_SCL_PIN           9
#define OLED_I2C_ADDRESS       0x3C
#define OLED_WIDTH             128
#define OLED_HEIGHT            64

// Default System Configurations
#define DEFAULT_WIFI_SSID      "IoT"
#define DEFAULT_WIFI_PASS      "agusramelan"

#define DEFAULT_AP_SSID        "RESS_GATEWAY_AP"
#define DEFAULT_AP_PASS        "12345678"

#define DEFAULT_MQTT_SERVER    "ressmqtt.sems.web.id"
#define DEFAULT_MQTT_PORT      11833
#define DEFAULT_BOARD_ID       "RB261107RFT001"
#define DEFAULT_MQTT_USER      "RB261107RFT001"
#define DEFAULT_MQTT_PASS      "RB261107RFT001"

#define DEFAULT_INTERVAL_MIN   1

// Link mode (stored as a number, never renumber): 0 Wi-Fi only, 1 Wi-Fi then LTE,
// 2 LTE then Wi-Fi, 3 LTE only. Mode 0 keeps the EC200 module switched off.
#define LINK_WIFI_ONLY         0
#define LINK_WIFI_THEN_LTE     1
#define LINK_LTE_THEN_WIFI     2
#define LINK_LTE_ONLY          3
#define DEFAULT_LINK_MODE      LINK_WIFI_THEN_LTE

// APN of the SIM. Auto = the APN the network gives, else a table by operator (Telkomsel: internet).
#define APN_AUTH_NONE          0
#define APN_AUTH_PAP           1
#define APN_AUTH_CHAP          2

// OTA update configuration. The manifest URL is configured from the web UI
// because each deployment may use a different GitHub repository or server.
#define OTA_PRODUCT_ID               "ress-logger-esp32s3"
#define DEFAULT_OTA_MANIFEST_URL     ""

// NTP Settings
#define NTP_SERVER_1           "pool.ntp.org"
#define NTP_SERVER_2           "time.nist.gov"
#define NTP_SERVER_3           "time.google.com"
#define TIMEZONE_OFFSET_S      0  // UTC per contract requirement
// Local time for CSV files and clocks, minutes from UTC (GMT+7); set on the web page.
#define DEFAULT_TZ_MINUTES     420
#define DAYLIGHT_OFFSET_S      0

// Minimum valid epoch timestamp (Contract: earlier ts is "unset clock", 2026-01-01 00:00:00 UTC = 1767225600)
#define MIN_VALID_EPOCH        1767225600ULL
