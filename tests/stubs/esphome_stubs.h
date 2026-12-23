#pragma once

// The part of ESPHome and ESP-IDF the tenways component uses, just enough to
// run it on a computer. Time only moves when a test moves test::now, and a
// little with every log line; what the component asks of the Bluetooth stack
// goes to a test::Radio. The states of BLEClientBase and ESP32BLETracker follow
// ESPHome 2026.12.1.

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace test {

inline uint32_t now = 1000;
inline bool verbose = false;
// Flash contents by preference key; survives a component, like a reboot.
inline std::map<uint32_t, std::vector<uint8_t>> flash;

// The Bluetooth stack of one client: takes its calls, and sends the events.
class Radio {
 public:
    virtual ~Radio() = default;
    virtual int open() = 0;
    virtual int close() = 0;
    virtual int register_for_notify(uint16_t handle) = 0;
    virtual int write(const uint8_t *data, size_t len, bool with_response) = 0;
};
// By the interface its client registered.
inline std::map<int, Radio *> radios;

__attribute__((format(printf, 3, 4))) inline void log(char level, const char *tag, const char *format, ...) {
    // Logging takes time, so the clock also moves within one loop().
    if (level == 'E' || level == 'W' || level == 'I')
        ++now;
    if (!verbose)
        return;
    printf("%7u [%c][%s] ", (unsigned) now, level, tag);
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    printf("\n");
}

}  // namespace test

// ESP-IDF

using esp_err_t = int;
using esp_gatt_if_t = int;
using esp_ble_addr_type_t = int;
using esp_bd_addr_t = uint8_t[6];

static constexpr esp_err_t ESP_OK = 0;
static constexpr int ESP_GATT_OK = 0;
static constexpr int ESP_GATT_IF_NONE = 0xFF;
static constexpr int ESP_GATT_WRITE_TYPE_NO_RSP = 1;
static constexpr int ESP_GATT_WRITE_TYPE_RSP = 2;
static constexpr int ESP_GATT_AUTH_REQ_NONE = 0;

enum esp_gattc_cb_event_t {
    ESP_GATTC_OPEN_EVT,
    ESP_GATTC_SEARCH_CMPL_EVT,
    ESP_GATTC_REG_FOR_NOTIFY_EVT,
    ESP_GATTC_WRITE_DESCR_EVT,
    ESP_GATTC_WRITE_CHAR_EVT,
    ESP_GATTC_NOTIFY_EVT,
    ESP_GATTC_DISCONNECT_EVT,
    ESP_GATTC_CLOSE_EVT,
};
enum esp_gap_ble_cb_event_t { ESP_GAP_BLE_UPDATE_CONN_PARAMS_EVT };

struct esp_ble_gattc_cb_param_t {
    struct {
        uint16_t conn_id;
        int status;
    } open;
    struct {
        uint16_t conn_id;
    } close;
    struct {
        uint16_t handle;
        int status;
    } reg_for_notify, write;
    struct {
        uint16_t handle;
        uint8_t *value;
        uint16_t value_len;
    } notify;
};
struct esp_ble_gap_cb_param_t {
    struct {
        esp_bd_addr_t bda;
        uint16_t conn_int, latency, timeout;
        int status;
    } update_conn_params;
};

inline esp_err_t esp_ble_gattc_write_char(int gattc_if, uint16_t, uint16_t, uint16_t len, uint8_t *data, int type,
                                          int) {
    return test::radios.at(gattc_if)->write(data, len, type == ESP_GATT_WRITE_TYPE_RSP);
}

inline void esp_fill_random(void *out, size_t len) {
    memset(out, 0x42, len);
}

// ESPHome

#define ESPHOME_LOG_LEVEL_VERBOSE 6
#define ESPHOME_LOG_LEVEL 6
#define ESP_LOGE(tag, ...) test::log('E', tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) test::log('W', tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) test::log('I', tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) test::log('D', tag, __VA_ARGS__)
#define ESP_LOGV(tag, ...) test::log('V', tag, __VA_ARGS__)
#define ESP_LOGCONFIG(tag, ...) test::log('C', tag, __VA_ARGS__)
#define LOG_SENSOR(prefix, type, obj) (void) (obj)
#define LOG_TEXT_SENSOR(prefix, type, obj) (void) (obj)
#define LOG_SWITCH(prefix, type, obj) (void) (obj)
#define YESNO(b) ((b) ? "YES" : "NO")

namespace esphome {

inline uint32_t millis() {
    return test::now;
}

inline uint32_t fnv1_hash(const std::string &text) {
    uint32_t hash = 2166136261UL;
    for (char c : text)
        hash = (hash * 16777619UL) ^ (uint8_t) c;
    return hash;
}

constexpr size_t format_hex_pretty_size(size_t len) {
    return len * 3 + 1;
}

template <size_t N>
void format_hex_pretty_to(char (&out)[N], const uint8_t *data, size_t len) {
    size_t pos = 0;
    out[0] = '\0';
    for (size_t i = 0; i < len; i++)
        pos += snprintf(out + pos, N - pos, "%02X ", data[i]);
}

struct ESPPreferenceObject {
    uint32_t key{0};
    template <class T>
    bool save(const T *value) {
        const auto *bytes = reinterpret_cast<const uint8_t *>(value);
        test::flash[this->key].assign(bytes, bytes + sizeof(T));
        return true;
    }
    template <class T>
    bool load(T *value) {
        const auto found = test::flash.find(this->key);
        if (found == test::flash.end() || found->second.size() != sizeof(T))
            return false;
        memcpy(static_cast<void *>(value), found->second.data(), sizeof(T));
        return true;
    }
};

struct ESPPreferences {
    template <class T>
    ESPPreferenceObject make_preference(uint32_t key) {
        return {key};
    }
    void sync() {}
};
inline ESPPreferences preferences;
inline ESPPreferences *global_preferences = &preferences;

template <class T>
class Parented {
 public:
    void set_parent(T *parent) { this->parent_ = parent; }

 protected:
    T *parent_{nullptr};
};

class Component {
 public:
    virtual ~Component() = default;
    virtual void setup() {}
    virtual void loop() {}
    virtual void dump_config() {}

    // Runs the timeouts that are due, as ESPHome's scheduler does.
    void run_timeouts() {
        for (size_t i = 0; i < this->timeouts_.size();) {
            if ((int32_t) (test::now - this->timeouts_[i].at) < 0) {
                i++;
                continue;
            }
            const auto callback = this->timeouts_[i].callback;
            this->timeouts_.erase(this->timeouts_.begin() + i);
            callback();
        }
    }

 protected:
    void set_timeout(const std::string &name, uint32_t delay, std::function<void()> &&callback) {
        this->cancel_timeout(name);
        this->timeouts_.push_back({name, test::now + delay, std::move(callback)});
    }
    void cancel_timeout(const std::string &name) {
        for (size_t i = 0; i < this->timeouts_.size(); i++) {
            if (this->timeouts_[i].name == name) {
                this->timeouts_.erase(this->timeouts_.begin() + i);
                return;
            }
        }
    }

 private:
    struct Timeout {
        std::string name;
        uint32_t at;
        std::function<void()> callback;
    };
    std::vector<Timeout> timeouts_;
};

struct ESPTime {
    uint8_t second, minute, hour, day_of_month, month;
    uint16_t year;
    bool is_valid() const { return this->year >= 2019; }
};

namespace time {
struct RealTimeClock {
    ESPTime value{};
    ESPTime now() const { return this->value; }
};
}  // namespace time

namespace sensor {
struct Sensor {
    float state{-1};
    unsigned published{0};
    bool has_state() const { return this->published > 0; }
    void publish_state(float value) {
        this->state = value;
        this->published++;
    }
};
}  // namespace sensor

namespace text_sensor {
struct TextSensor {
    std::string state;
    void publish_state(const std::string &value) { this->state = value; }
};
}  // namespace text_sensor

namespace switch_ {
class Switch {
 public:
    virtual ~Switch() = default;
    bool state{false};
    void publish_state(bool value) { this->state = value; }
    void turn_on() { this->write_state(true); }
    void turn_off() { this->write_state(false); }

 protected:
    virtual void write_state(bool state) = 0;
};
}  // namespace switch_

namespace button {
class Button {
 public:
    virtual ~Button() = default;
    void press() { this->press_action(); }

 protected:
    virtual void press_action() = 0;
};
}  // namespace button

namespace esp32_ble {
static constexpr size_t UUID_STR_LEN = 37;
}  // namespace esp32_ble

namespace esp32_ble_tracker {

struct ESPBTUUID {
    std::string text;
    static ESPBTUUID from_raw(const char *text) { return {text}; }
    bool operator==(const ESPBTUUID &other) const { return this->text == other.text; }
    const char *to_str(char *out) const {
        snprintf(out, esp32_ble::UUID_STR_LEN, "%s", this->text.c_str());
        return out;
    }
};

enum class ClientState { INIT, DISCONNECTING, IDLE, DISCOVERED, CONNECTING, CONNECTED, ESTABLISHED };

struct ESPBTDevice {
    static constexpr size_t MAC_ADDRESS_PRETTY_BUFFER_SIZE = 18;
    std::string name;
    uint64_t address{0};
    std::vector<ESPBTUUID> service_uuids;

    const std::string &get_name() const { return this->name; }
    uint64_t address_uint64() const { return this->address; }
    int get_address_type() const { return 0; }
    const std::vector<ESPBTUUID> &get_service_uuids() const { return this->service_uuids; }
    const char *address_str_to(char *out) const {
        snprintf(out, MAC_ADDRESS_PRETTY_BUFFER_SIZE, "%012llX", (unsigned long long) this->address);
        return out;
    }
};

class ESPBTClient {
 public:
    virtual ~ESPBTClient() = default;
    virtual void connect() = 0;
    virtual void disconnect() = 0;
    virtual void set_state(ClientState state) {
        this->set_state_internal_(state);
        if (state == ClientState::IDLE)
            this->want_disconnect_ = false;
    }
    ClientState state() const { return this->state_; }

 protected:
    void set_state_internal_(ClientState state);

    bool want_disconnect_{false};

 private:
    ClientState state_{ClientState::IDLE};
};

struct ESP32BLETracker {
    std::vector<ESPBTClient *> clients;
    bool scanning{true};
    bool continuous{true};
    // Like the real one, loop() only looks again after a client changed state.
    bool client_changed{false};

    void set_scan_continuous(bool value) { this->continuous = value; }
    void stop_scan() {
        this->continuous = false;
        this->scanning = false;
    }
    void loop() {
        if (!this->client_changed)
            return;
        this->client_changed = false;
        ESPBTClient *discovered = nullptr;
        bool connecting = false, disconnecting = false;
        for (auto *client : this->clients) {
            if (client->state() == ClientState::DISCOVERED && discovered == nullptr)
                discovered = client;
            connecting |= client->state() == ClientState::CONNECTING;
            disconnecting |= client->state() == ClientState::DISCONNECTING;
        }
        if (this->continuous && !connecting && !disconnecting && discovered == nullptr)
            this->scanning = true;
        if (discovered != nullptr && !connecting) {
            this->scanning = false;
            discovered->connect();
        }
    }
};
inline ESP32BLETracker tracker;
inline ESP32BLETracker *global_esp32_ble_tracker = &tracker;

inline void ESPBTClient::set_state_internal_(ClientState state) {
    this->state_ = state;
    tracker.client_changed = true;
}

}  // namespace esp32_ble_tracker

namespace esp32_ble_client {

namespace espbt = esphome::esp32_ble_tracker;

struct BLEDescriptor {
    uint16_t handle;
};

struct BLECharacteristic {
    espbt::ESPBTUUID uuid;
    uint16_t handle;
    int properties;
    BLEDescriptor *config_descriptor;
};

struct BLEService {
    espbt::ESPBTUUID uuid;
    std::vector<BLECharacteristic *> characteristics;
    void parse_characteristics() {}
};

class BLEClientBase : public Component, public espbt::ESPBTClient {
 public:
    void loop() override {
        if (this->state() == espbt::ClientState::DISCONNECTING &&
            test::now - this->disconnecting_started_ > DISCONNECTING_TIMEOUT)
            this->set_idle_();
    }
    virtual bool parse_device(const espbt::ESPBTDevice &device) = 0;
    void connect() override {
        this->conn_id_ = UNSET_CONN_ID;
        this->set_state(espbt::ClientState::CONNECTING);
        if (test::radios.at(this->gattc_if_)->open() != ESP_OK)
            this->set_state(espbt::ClientState::IDLE);
    }
    void disconnect() override {
        if (this->state() == espbt::ClientState::IDLE || this->state() == espbt::ClientState::DISCONNECTING)
            return;
        // The stack cannot cancel an open: the link is closed once it is up.
        if (this->state() == espbt::ClientState::CONNECTING || this->conn_id_ == UNSET_CONN_ID) {
            this->want_disconnect_ = true;
            return;
        }
        this->close_();
    }
    virtual bool gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                                     esp_ble_gattc_cb_param_t *param) {
        if (gattc_if != this->gattc_if_)
            return false;
        switch (event) {
            case ESP_GATTC_OPEN_EVT:
                if (this->state() == espbt::ClientState::IDLE)
                    break;
                if (param->open.status != ESP_GATT_OK) {
                    this->set_idle_();
                    break;
                }
                this->conn_id_ = param->open.conn_id;
                if (this->want_disconnect_) {
                    this->close_();
                } else {
                    this->set_state(espbt::ClientState::CONNECTED);
                }
                break;
            case ESP_GATTC_SEARCH_CMPL_EVT:
                this->set_state_internal_(espbt::ClientState::ESTABLISHED);
                break;
            case ESP_GATTC_DISCONNECT_EVT:
                // Without a link it is left over from the previous one.
                if (this->state() != espbt::ClientState::IDLE && this->conn_id_ != UNSET_CONN_ID) {
                    this->services_.clear();
                    this->set_disconnecting_();
                }
                break;
            case ESP_GATTC_CLOSE_EVT:
                if (this->conn_id_ != param->close.conn_id)
                    return false;
                this->services_.clear();
                this->set_idle_();
                break;
            default:
                break;
        }
        return true;
    }
    virtual void gap_event_handler(esp_gap_ble_cb_event_t, esp_ble_gap_cb_param_t *) {}
    bool connected() { return this->state() == espbt::ClientState::ESTABLISHED; }

    void set_address(uint64_t address) { this->address_ = address; }
    uint64_t get_address() const { return this->address_; }
    int get_gattc_if() const { return this->gattc_if_; }
    void set_remote_addr_type(esp_ble_addr_type_t) {}
    bool check_addr(esp_bd_addr_t &) { return true; }

    BLEService *get_service(const espbt::ESPBTUUID &uuid) {
        for (auto *service : this->services_) {
            if (service->uuid == uuid)
                return service;
        }
        return nullptr;
    }
    BLECharacteristic *get_characteristic(const espbt::ESPBTUUID &service_uuid, const espbt::ESPBTUUID &uuid) {
        auto *service = this->get_service(service_uuid);
        if (service == nullptr)
            return nullptr;
        for (auto *characteristic : service->characteristics) {
            if (characteristic->uuid == uuid)
                return characteristic;
        }
        return nullptr;
    }
    BLEDescriptor *get_config_descriptor(uint16_t handle) {
        for (auto *service : this->services_) {
            for (auto *characteristic : service->characteristics) {
                if (characteristic->handle == handle)
                    return characteristic->config_descriptor;
            }
        }
        return nullptr;
    }
    esp_err_t register_for_notify(uint16_t handle) {
        return test::radios.at(this->gattc_if_)->register_for_notify(handle);
    }

 protected:
    static constexpr uint16_t UNSET_CONN_ID = 0xFFFF;
    static constexpr uint32_t DISCONNECTING_TIMEOUT = 10000;

    void close_() {
        test::radios.at(this->gattc_if_)->close();
        this->set_disconnecting_();
    }
    void set_disconnecting_() {
        this->disconnecting_started_ = test::now;
        this->set_state(espbt::ClientState::DISCONNECTING);
    }
    void set_idle_() {
        this->set_state(espbt::ClientState::IDLE);
        this->conn_id_ = UNSET_CONN_ID;
    }

    int gattc_if_{ESP_GATT_IF_NONE};
    uint16_t conn_id_{UNSET_CONN_ID};
    std::vector<BLEService *> services_;

 private:
    uint64_t address_{0};
    uint32_t disconnecting_started_{0};
};

}  // namespace esp32_ble_client

}  // namespace esphome
