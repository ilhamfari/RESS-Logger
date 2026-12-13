/**
  * @file    ress_config.h
  * @brief   Application-level configuration for the RESS V logger.
  */

#ifndef RESS_CONFIG_H
#define RESS_CONFIG_H

#define RESS_DEVICE_ID             "RESS01"
#define RESS_FW_VERSION            "0.1.0"

/* Modbus RTU bus (USART1 / RS485, auto-direction, 9600 bps).
 * Meter is 8E1, GoodWe is 8N2, and Sungrow is 8N1; the driver switches
 * framing before polling each device. */
#define RESS_MODBUS_BAUD           9600U

#define RESS_METER_SLAVE_ID        0x01U
#define RESS_METER_POLL_MS         1000U

#define RESS_GOODWE_SLAVE_ID       0xF7U
#define RESS_GOODWE_POLL_MS        5000U
/* 0 = SDTG2/MS/DNS/XS (addresses 544-566),
 * 1 = MT/SMT (addresses 768-800 and 850-851). */
#define RESS_GOODWE_MT             0

#define RESS_SUNGROW_SLAVE_ID      0x03U
#define RESS_SUNGROW_POLL_MS       5000U

/* An inverter that stops answering is retried this slowly so it cannot
 * starve the meter (each silent attempt costs a 200 ms timeout). */
#define RESS_INVERTER_OFFLINE_RETRY_MS  15000U

/* RTC read period for timestamps */
#define RESS_RTC_REFRESH_MS        1000U
/* The DS3231 is read again to correct the software clock, and sooner if it did
 * not answer. The ESP32 sends NTP time every 10 minutes while it works. */
#define RESS_RTC_SYNC_MS           60000U
#define RESS_RTC_RETRY_MS          30000U
#define RESS_NTP_FRESH_MS          900000UL

/* Local time of CSV files and the console, minutes from UTC (GMT+7). The web
 * page changes it. The RTC, records and MQTT timestamps stay UTC. */
#define RESS_TZ_DEFAULT_MIN        420

/* Number of relay channels (PA7, PC0) */
#define RESS_RELAY_COUNT           2U

/* USART2 to the ESP32; must match STM32_BAUD_RATE in ESP32/include/config.h. */
#define RESS_ESP_BAUD   460800UL

#endif /* RESS_CONFIG_H */
