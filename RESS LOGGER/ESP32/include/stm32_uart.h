#pragma once

#include <Arduino.h>
#include "modbus_config.h"
#include "io_config.h"

enum class GenericValueType : uint8_t { NONE=0, U32, I32, FLOAT, TEXT, FIXED };

struct GenericPointTelemetry {
    bool valid;
    char key[MODBUS_KEY_LENGTH];
    GenericValueType type;
    union {
        uint32_t u32;
        int32_t i32;
        float real;
        double number;           // FIXED: counter totals keep every digit
        char text[33];
    } value;
};

struct GenericDeviceTelemetry {
    bool enabled;
    bool online;
    char device_key[MODBUS_KEY_LENGTH];
    uint8_t point_count;
    uint16_t first_point;        // index into GenericTable::points
};

// The Modbus devices, then the board inputs ("io") in the last slot.
constexpr uint8_t GENERIC_IO_SLOT = MODBUS_DEVICE_SLOTS;
constexpr uint8_t GENERIC_SLOTS = MODBUS_DEVICE_SLOTS + 1;

// All devices share one pool of values.
struct GenericTable {
    GenericDeviceTelemetry devices[GENERIC_SLOTS];
    GenericPointTelemetry points[MODBUS_TOTAL_POINTS + IO_COUNT];
    uint16_t point_count;
};

struct LarkinTelemetry {
    bool online;
    float ua, ub, uc;
    float ia, ib, ic;
    float p_total, q_total, s_total;
    float pf_avg, freq;
    bool has_e_imp;
    float e_imp;
    bool has_e_exp;
    float e_exp;
};

struct InverterTelemetry {
    bool online;
    bool has_vpv;
    float vpv;
    bool has_ipv;
    float ipv;
    bool has_ppv;
    float ppv;
    bool has_energy;
    float energy_kwh;
    bool has_pout;
    float pout;
    bool has_pload;
    float pload;
    bool has_temp;
    float temp;
    bool has_status;
    char status[32];
};

struct GoodWeTelemetry {
    bool online;
    bool has_device_serial; char device_serial[20];
    bool has_device_type; char device_type[20];
    bool has_error_code; uint32_t error_code;
    bool has_operating_hours; uint32_t operating_hours_total;
    bool has_working_status; char working_status[20];
    bool has_grid_connection_status; char grid_connection_status[20];
    bool has_inverter_temperature; float inverter_temperature;
    bool has_mppt1_voltage; float mppt1_voltage;
    bool has_mppt1_current; float mppt1_current;
    bool has_mppt1_power; float mppt1_power;
    bool has_mppt2_voltage; float mppt2_voltage;
    bool has_mppt2_current; float mppt2_current;
    bool has_mppt2_power; float mppt2_power;
    bool has_pv_power_total; float pv_power_total;
    bool has_insulation_resistance; float insulation_resistance;
    bool has_leakage_current; float leakage_current;
    bool has_active_power; float active_power;
    bool has_reactive_power; float reactive_power;
    bool has_power_factor; float power_factor;
    bool has_phase_a_voltage; float phase_a_voltage;
    bool has_phase_b_voltage; float phase_b_voltage;
    bool has_phase_c_voltage; float phase_c_voltage;
    bool has_phase_a_current; float phase_a_current;
    bool has_phase_b_current; float phase_b_current;
    bool has_phase_c_current; float phase_c_current;
    bool has_phase_a_frequency; float phase_a_frequency;
    bool has_phase_b_frequency; float phase_b_frequency;
    bool has_phase_c_frequency; float phase_c_frequency;
    bool has_grid_frequency; float grid_frequency;
    bool has_line_ab_voltage; float line_ab_voltage;
    bool has_line_bc_voltage; float line_bc_voltage;
    bool has_line_ca_voltage; float line_ca_voltage;
    bool has_energy_total; float energy_total;
    bool has_energy_today; float energy_today;
};

struct GatewayTelemetry {
    bool valid;
    int16_t rssi;
    uint32_t uptime;
    char fw_version[20];
};

struct RelayState {
    uint8_t r1, r2, r3, r4;
    bool valid;
};

struct TelemetrySnapshot {
    uint32_t seq;
    uint32_t epoch;
    bool replayed;
    uint32_t config_revision;
    GenericTable modbus;
    LarkinTelemetry larkin;
    GoodWeTelemetry goodwe;
    InverterTelemetry sungrow;
    GatewayTelemetry gateway;
    RelayState relay;
    bool complete;
    uint32_t received_tick;
};

typedef void (*SnapshotCallback)(const TelemetrySnapshot &snapshot);
typedef void (*RelayAckCallback)(uint8_t channel, uint8_t state);

class STM32UARTBridge {
public:
    static void init();
    static void process();

    // Heartbeat ($STAT,...), not echoed to the console.
    static void sendStatus(const char *payload);
    // One Ethernet frame for the cable ($NETF,TX,<hex>), 14..1514 bytes. Blocks up to 70 ms.
    static bool sendEthFrame(const uint8_t *frame, size_t length);
    // Latest $ACK,STAT answer; false if none in the last 35 s.
    static bool getStmStatus(uint32_t &revision, bool &waiting, uint32_t &resets);
    static bool sendAckTelemetry(uint32_t seq, bool success);
    static bool sendRelayCommand(uint8_t channel, uint8_t state);
    static bool sendGoodWeEnable(bool enabled);
    static bool sendInverterCommand(uint8_t action); // 0=off 1=on 2=restart
    static bool sendModbusConfig(const ModbusSystemConfig &config);
    // The board input setup travels with every Modbus setup.
    static void setInputs(const IoSystemConfig *inputs);
    // Sets a pulse counter's total. False if the STM32 did not accept it.
    static bool setCounter(uint8_t channel, double total);

    // ---- Backup of this ESP32's settings in the STM32 EEPROM (see restore.h) ----
    // The STM32 stores opaque bytes with a stamp. The ids match BACKUP_* there.
    static constexpr uint8_t BACKUP_NET = 1;
    static constexpr uint8_t BACKUP_NAMES = 2;
    enum class BackupResult : uint8_t { OK, EMPTY, NO_ANSWER, DAMAGED };
    struct BackupInfo {
        bool answered;     // false: the STM32 did not reply
        bool present;      // a valid copy is stored
        uint16_t length;
        uint32_t crc;
        uint32_t stamp;
    };
    static BackupInfo backupInfo(uint8_t id);
    static bool backupPut(uint8_t id, const uint8_t *data, uint16_t size, uint32_t stamp);
    static BackupResult backupGet(uint8_t id, uint8_t *buffer, uint16_t capacity, uint16_t &size, uint32_t &stamp);

    // The Modbus and input setup stored in the STM32. setupRevision(): false if
    // the STM32 did not reply; revision 0 means it holds no setup. readSetup()
    // fills 'cfg' and 'io' (without names) from the STM32. Both wait for it.
    static bool setupRevision(uint32_t &revision);
    static bool readSetup(ModbusSystemConfig &cfg, IoSystemConfig &io, uint32_t &revision);

    // Writes the names of this setup to the backup if the STM32 holds other
    // ones. True if the STM32 holds the right names afterwards. sendModbusConfig()
    // does this by itself; namesStored() is false if that did not work.
    static bool pushNames(const ModbusSystemConfig &config);
    static bool namesStored();
    // Called while a long transfer waits (the heartbeat to the STM32 must go on).
    static void setKeepAlive(void (*callback)());

    // ---- Ethernet (the W5500 is on the STM32; it owns the setting) ----
    // state: 0 no W5500, 1 no cable, 2 waiting for DHCP, 3 connected (DHCP), 4 connected (static)
    struct EthernetStatus {
        bool valid;
        uint8_t state;
        bool link;
        bool fallback;          // static address because DHCP gave no answer
        uint8_t mode;           // 0 DHCP (static = fallback), 1 static only
        char ip[16], mask[16], gw[16], dns[16];
        char set_ip[16], set_mask[16], set_gw[16], set_dns[16];
        char mac[13];
    };
    // From the latest heartbeat answer: no request. False if the STM32 did not report it.
    static bool ethernetLive(uint8_t &state, char *ip /* 16 bytes */);
    // Asks the STM32 for everything (waits). False if it did not answer.
    static bool ethernetGet(EthernetStatus &out);
    // Sets DHCP (mode 0, address empty) or static; reason says why it was refused.
    static bool ethernetSet(uint8_t mode, const char *ip, const char *mask, const char *gw, const char *dns,
                            String &reason);
    // One Modbus read on an RS485 port, for the web "Test a request" card. Waits
    // for the STM32. Returns false if it did not answer; otherwise ok tells
    // whether result holds the response bytes (hex) or an error name.
    static bool rawRequest(uint8_t channel, uint32_t baud, uint8_t format,
                           const char *hex, bool &ok, String &result);
    static bool sendTimeSync(uint16_t year, uint8_t month, uint8_t date,
                             uint8_t hour, uint8_t minute, uint8_t second, uint32_t epoch);

    static uint8_t calcChecksum(const char *payload);

    static void setOnSnapshotReceived(SnapshotCallback cb);
    static void setOnRelayAck(RelayAckCallback cb);

    // True once the STM32 acknowledged our latest $CMD,TIME. Cleared when the
    // STM32 asks for the time again ($REQ,TIME), e.g. after it was reset.
    static bool isTimeAcked();
    static int32_t secondsSinceLastFrame();   // -1: nothing received since boot
    static uint32_t linesLost();              // lines from the STM32 dropped because the loop was too slow
    static void rxByte(char c);               // one byte from the STM32 (the reader task; the PC tests via process())
    static void setOnTimeRequest(void (*cb)());

    // Current values for the open web page, separate from the logged snapshot
    // (no SD, no MQTT). requestLive() is rate limited; getLiveDevices() returns
    // nullptr when nothing recent has arrived.
    static void requestLive();
    static const GenericTable *getLiveDevices();

    static const TelemetrySnapshot& getLatestSnapshot();
    static const RelayState& getLatestRelay();

private:
    static void handleLine(char *line);
    static void parseLarkin(char *args[], size_t count);
    static void parseInverter(InverterTelemetry &inv, char *args[], size_t count);
    static void parseGoodWeGroup(const char *group, char *args[], size_t count);
    static void parseRelay(char *args[], size_t count);
    static void handleSetupLine(char *args[], size_t count);
};
