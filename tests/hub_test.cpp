// Host tests of the BLE hub: the real component against simulated displays,
// on the small ESPHome stand-in of tests/stubs. Pass -v for the component's log.

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <initializer_list>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "crypto.h"
#include "protocol.h"
#include "tenways.h"

using namespace esphome;
using namespace esphome::tenways;
namespace protocol = esphome::tenways::protocol;
using Bytes = std::vector<uint8_t>;
using ClientState = esp32_ble_tracker::ClientState;

static int failures = 0;

static void check(bool ok, const char *what) {
    if (!ok) {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

static constexpr uint16_t NOTIFY_HANDLE = 10;
static constexpr uint16_t WRITE_HANDLE = 11;
static constexpr uint16_t CONFIG_HANDLE = 12;
static constexpr uint32_t NEVER = 0;

// A display as the bridge sees it: answers reads from its fields, in the frames
// of its transport, encrypted when it wants that.
class Display {
 public:
    explicit Display(bool king_meter) : king_meter(king_meter) {
        const std::string base =
            king_meter ? "4348000%-f001-4b49-4e47-204d45544552" : "6e40000%-b5a3-f393-e0a9-e50e24dcca9e";
        const auto uuid = [&base](char digit) {
            std::string text = base;
            text[text.find('%')] = digit;
            return esp32_ble_tracker::ESPBTUUID{text};
        };
        this->notify_ = {uuid('3'), NOTIFY_HANDLE, 0x10, &this->config_};
        this->write_ = {uuid('2'), WRITE_HANDLE, 0x08, nullptr};
        this->service = {uuid('1'), {&this->notify_, &this->write_}};
    }

    Display(const Display &) = delete;  // the service points into it

    const bool king_meter;
    esp32_ble_client::BLEService service;
    std::map<uint8_t, Bytes> fields;
    // How it behaves.
    bool silent{false};
    bool crc_low_first{false};       // the request CRC order a King Meter display accepts
    bool needs_encryption{false};    // answers plain requests with an AT+ error
    bool silent_unencrypted{false};  // needs encryption, but stays silent instead
    bool rejects_handshake{false};   // answers the handshake with an AT+ error
    bool legacy_only{false};         // a CGO600 that only knows the older requests
    bool ignores_writes{false};
    unsigned drop_replies{0};  // loses this many replies
    // How its connection goes; a delay of NEVER means the event does not come.
    bool open_refused{false};
    uint32_t open_delay{100};
    int open_status{ESP_GATT_OK};
    uint32_t discovery_delay{200};
    int subscribe_status{ESP_GATT_OK};
    uint32_t confirm_delay{50};
    bool needs_response{false};  // refuses writes without response
    uint32_t latency{60};
    size_t mtu{244};

    // What it saw.
    unsigned connections{0};
    std::vector<Bytes> writes;    // as sent
    std::vector<Bytes> requests;  // decrypted
    std::vector<bool> with_response;

    struct Notification {
        uint32_t at;
        Bytes data;
    };
    std::deque<Notification> outbox;

    void on_connect() {
        ++this->connections;
        this->session_.reset();
        this->outbox.clear();
    }

    void on_write(const Bytes &data, bool response) {
        this->writes.push_back(data);
        this->with_response.push_back(response);
        if (this->silent)
            return;
        if (data[0] == 0xA5) {
            uint8_t plain[64];
            const size_t len = this->session_.unwrap(data.data(), data.size(), plain, sizeof(plain));
            if (len > 0)
                this->on_request_(Bytes(plain, plain + len));
            return;
        }
        const uint8_t key = this->king_meter ? data[4] : data[2];
        if (key == protocol::KEY_HANDSHAKE_RANDOM || key == protocol::KEY_HANDSHAKE_IV) {
            this->on_handshake_(data, key);
            return;
        }
        if (this->needs_encryption) {
            this->send_error();
            return;
        }
        if (!this->silent_unencrypted)
            this->on_request_(data);
    }

    void send(const Bytes &data) {
        for (size_t pos = 0; pos < data.size(); pos += this->mtu) {
            const size_t end = std::min(data.size(), pos + this->mtu);
            this->outbox.push_back({test::now + this->latency, Bytes(data.begin() + pos, data.begin() + end)});
        }
    }
    void send_error() {
        static const char ERROR[] = "AT+NAME=Tenways\r\n";
        this->send(Bytes(ERROR, ERROR + strlen(ERROR)));
    }

    static Bytes finish(Bytes body, bool low_first = false) {
        const uint16_t crc = protocol::crc16(body.data(), body.size());
        body.push_back(low_first ? crc & 0xFF : crc >> 8);
        body.push_back(low_first ? crc >> 8 : crc & 0xFF);
        body.push_back(0x45);
        return body;
    }

    bool got_request(const Bytes &start) const {
        for (const auto &request : this->requests) {
            if (request.size() >= start.size() && std::equal(start.begin(), start.end(), request.begin()))
                return true;
        }
        return false;
    }

    // Sends a frame the way the current session wants it.
    void send_frame(const Bytes &frame) {
        if (!this->session_.active()) {
            this->send(frame);
            return;
        }
        uint8_t packet[300];
        const size_t len = this->session_.wrap(frame.data(), frame.size(), packet, sizeof(packet));
        this->send(Bytes(packet, packet + len));
    }

 private:
    void on_handshake_(const Bytes &data, uint8_t key) {
        if (this->rejects_handshake) {
            this->send_error();
            return;
        }
        if (!this->needs_encryption && !this->silent_unencrypted)
            return;
        const uint8_t value = key == protocol::KEY_HANDSHAKE_RANDOM ? 0x07 : 0x09;
        if (key == protocol::KEY_HANDSHAKE_RANDOM) {
            memcpy(this->app_random_, data.data() + (this->king_meter ? 6 : 4), sizeof(this->app_random_));
        }
        Bytes body = this->king_meter ? Bytes{data[0], 0x00, 0x13, 0x01, key, 0x10} : Bytes{data[0], 0x12, key, 0x10};
        body.insert(body.end(), 16, value);
        this->send(finish(body));
        if (key == protocol::KEY_HANDSHAKE_IV) {
            uint8_t device_random[16], iv[16], session_key[32];
            memset(device_random, 0x07, sizeof(device_random));
            memset(iv, 0x09, sizeof(iv));
            protocol::derive_session_key(this->app_random_, device_random, session_key);
            this->session_.start(session_key, iv);
        }
    }

    void on_request_(const Bytes &data) {
        this->requests.push_back(data);
        const size_t size = data.size();
        const uint16_t crc = protocol::crc16(data.data(), size - 3);
        const bool low_first = crc == (data[size - 3] | data[size - 2] << 8);
        if (this->king_meter && low_first != this->crc_low_first)
            return;
        Bytes entries;
        if (data[0] == (this->king_meter ? 0x63 : 0x57)) {
            const size_t at = this->king_meter ? 4 : 2;
            if (!this->king_meter && data[2] == 0xFE) {
                this->reply_fields_(Bytes(data.begin() + 4, data.end() - 3));
            } else if (!this->ignores_writes && data[at + 1] == 1) {
                this->fields[data[at]] = {data[at + 2]};
            }
            return;
        }
        if (!this->legacy_only)
            this->reply_fields_(Bytes(data.begin() + (this->king_meter ? 4 : 2), data.end() - 3));
    }

    void reply_fields_(const Bytes &keys) {
        if (this->drop_replies > 0) {
            --this->drop_replies;
            return;
        }
        Bytes entries;
        uint8_t count = 0;
        for (uint8_t key : keys) {
            const auto field = this->fields.find(key);
            if (field == this->fields.end())
                continue;
            ++count;
            entries.push_back(key);
            entries.push_back((uint8_t) field->second.size());
            entries.insert(entries.end(), field->second.begin(), field->second.end());
        }
        if (count == 0)
            return;
        Bytes body = this->king_meter ? Bytes{0x62, 0x00, (uint8_t) (entries.size() + 1), count}
                                      : Bytes{0x52, (uint8_t) entries.size()};
        body.insert(body.end(), entries.begin(), entries.end());
        this->send_frame(finish(body, this->crc_low_first));
    }

    esp32_ble_client::BLEDescriptor config_{CONFIG_HANDLE};
    esp32_ble_client::BLECharacteristic notify_;
    esp32_ble_client::BLECharacteristic write_;
    uint8_t app_random_[16]{};
    protocol::Session session_;
};

struct Cgo600 : Display {
    Cgo600() : Display(false) {
        this->fields = {{protocol::FIELD_BATTERY, {57}},       {protocol::FIELD_ODOMETER, {0x30, 0x39}},
                        {protocol::FIELD_SPEED, {0x00, 0xC8}}, {protocol::FIELD_LIGHT, {0}},
                        {protocol::FIELD_SN, {'S', 'N', '1'}}, {protocol::FIELD_FIRMWARE, {'V', '2'}}};
    }
};

struct KingMeter : Display {
    KingMeter() : Display(true) {
        this->fields = {{0x04, {1, 2, 3}}, {0x05, {'S', 'N', '1'}}, {0x06, {0x00, 0xC8}}, {0x0F, {57}}, {0x11, {0}}};
    }
};

// One block of the component with its entities, and the Bluetooth stack between
// it and a display.
struct Bridge : TenwaysComponent, test::Radio {
    explicit Bridge(std::initializer_list<std::string> names = {"CGO", "AGOX", "Longtail"}) {
        static int next_gattc_if = 1;
        this->gattc_if_ = next_gattc_if++;
        test::radios[this->gattc_if_] = this;
        esp32_ble_tracker::tracker.clients.push_back(this);
        bridges().push_back(this);
        this->set_storage_key("bike");
        this->set_device_names(names);
        this->set_battery_sensor(&this->battery);
        this->set_speed_sensor(&this->speed);
        this->set_odometer_sensor(&this->odometer);
        this->set_power_sensor(&this->power);
        this->set_serial_number_text_sensor(&this->serial);
        this->set_firmware_version_text_sensor(&this->firmware);
        this->set_ble_status_text_sensor(&this->status);
        this->light.set_parent(this);
        this->set_light_switch(&this->light);
        this->clear_trip_button.set_parent(this);
        this->setup();
    }
    // Components live forever on the ESP32; the tests start over.
    ~Bridge() override {
        const auto forget = [this](auto &list) { list.erase(std::remove(list.begin(), list.end(), this), list.end()); };
        forget(instances_);
        forget(bike_scan_v2::users());
        forget(bike_scan_v2::in_setup());
        forget(esp32_ble_tracker::tracker.clients);
        forget(bridges());
        test::radios.erase(this->gattc_if_);
        if (bridges().empty()) {
            bike_scan_v2::paused() = false;
            esp32_ble_tracker::tracker = {};
        }
    }

    sensor::Sensor battery, speed, odometer, power;
    text_sensor::TextSensor serial, firmware, status;
    TenwaysLightSwitch light;
    TenwaysClearTripButton clear_trip_button;
    Display *display{nullptr};
    unsigned closes{0};  // times the component closed the link

    static constexpr uint64_t ADDRESS = 0xA4C138000001;

    bool see(const char *name, uint64_t address = ADDRESS, std::vector<esp32_ble_tracker::ESPBTUUID> uuids = {}) {
        return this->parse_device({name, address, std::move(uuids)});
    }
    // Sees the display's advertisement; run() then connects.
    bool find(const char *name, Display &target, uint64_t address = ADDRESS) {
        this->display = &target;
        return this->see(name, address, {target.service.uuid});
    }
    // And runs until the display is subscribed to.
    bool join(const char *name, Display &target, uint64_t address = ADDRESS) {
        if (!this->find(name, target, address))
            return false;
        for (unsigned i = 0; i < 100 && this->status.state != "handshake"; i++)
            run(10);
        return this->status.state == "handshake";
    }
    void notify(Bytes data) {
        esp_ble_gattc_cb_param_t param{};
        param.notify = {NOTIFY_HANDLE, data.data(), (uint16_t) data.size()};
        this->gattc_event_handler(ESP_GATTC_NOTIFY_EVT, this->gattc_if_, &param);
    }
    // The bike goes out of range: the stack reports it, and closes the link later.
    void lose_link(uint32_t close_delay = 100) {
        this->events_.clear();
        this->send_event_(0, ESP_GATTC_DISCONNECT_EVT, {});
        this->send_close_(close_delay);
    }
    bool encrypted() const { return this->enc_session_.active(); }

    // Runs every bridge.
    static void run(uint32_t ms) {
        for (const uint32_t end = test::now + ms; (int32_t) (end - test::now) > 0;) {
            test::now += 10;
            for (auto *bridge : bridges())
                bridge->step_();
            esp32_ble_tracker::tracker.loop();
        }
    }

    // The stack.
    int open() override {
        if (this->display != nullptr && this->display->open_refused)
            return -1;
        if (this->display == nullptr || this->display->open_delay == NEVER)
            return ESP_OK;
        esp_ble_gattc_cb_param_t param{};
        param.open = {++this->link_id_, this->display->open_status};
        // The stack reports a failed open as a disconnect first.
        if (this->display->open_status != ESP_GATT_OK)
            this->send_event_(this->display->open_delay, ESP_GATTC_DISCONNECT_EVT, {});
        this->send_event_(this->display->open_delay, ESP_GATTC_OPEN_EVT, param);
        if (this->display->open_status == ESP_GATT_OK && this->display->discovery_delay != NEVER)
            this->send_event_(this->display->open_delay + this->display->discovery_delay, ESP_GATTC_SEARCH_CMPL_EVT,
                              {});
        return ESP_OK;
    }
    int close() override {
        ++this->closes;
        this->events_.clear();
        // The order of the stack when the client closes the link.
        this->send_close_(100);
        this->send_event_(150, ESP_GATTC_DISCONNECT_EVT, {});
        return ESP_OK;
    }
    int register_for_notify(uint16_t handle) override {
        esp_ble_gattc_cb_param_t param{};
        param.reg_for_notify = {handle, this->display->subscribe_status};
        this->send_event_(10, ESP_GATTC_REG_FOR_NOTIFY_EVT, param);
        return ESP_OK;
    }
    int write(const uint8_t *data, size_t len, bool with_response) override {
        if (this->display->needs_response && !with_response)
            return -1;
        this->display->on_write(Bytes(data, data + len), with_response);
        return ESP_OK;
    }

 private:
    struct Event {
        uint32_t at;
        esp_gattc_cb_event_t event;
        esp_ble_gattc_cb_param_t param;
    };

    static std::vector<Bridge *> &bridges() {
        static std::vector<Bridge *> list;
        return list;
    }

    void send_event_(uint32_t delay, esp_gattc_cb_event_t event, const esp_ble_gattc_cb_param_t &param) {
        this->events_.push_back({test::now + delay, event, param});
    }
    void send_close_(uint32_t delay) {
        esp_ble_gattc_cb_param_t param{};
        param.close = {this->link_id_};
        if (delay != NEVER)
            this->send_event_(delay, ESP_GATTC_CLOSE_EVT, param);
    }

    void handle_event_(Event event) {
        if (event.event == ESP_GATTC_OPEN_EVT && event.param.open.status == ESP_GATT_OK)
            this->display->on_connect();
        // The base class finds the services before the component hears of them.
        if (event.event == ESP_GATTC_SEARCH_CMPL_EVT)
            this->services_ = {&this->display->service};
        this->gattc_event_handler(event.event, this->gattc_if_, &event.param);
        // The base class then writes the descriptor that enables notifications.
        if (event.event == ESP_GATTC_REG_FOR_NOTIFY_EVT && this->display->confirm_delay != NEVER) {
            esp_ble_gattc_cb_param_t param{};
            param.write = {CONFIG_HANDLE, ESP_GATT_OK};
            this->send_event_(this->display->confirm_delay, ESP_GATTC_WRITE_DESCR_EVT, param);
        }
    }

    void step_() {
        const auto due = [](uint32_t at) { return (int32_t) (test::now - at) >= 0; };
        for (size_t i = 0; i < this->events_.size();) {
            if (!due(this->events_[i].at)) {
                i++;
                continue;
            }
            const Event event = this->events_[i];
            this->events_.erase(this->events_.begin() + i);
            this->handle_event_(event);
            i = 0;  // the handler may have changed the list
        }
        while (this->display != nullptr && this->connected() && !this->display->outbox.empty() &&
               due(this->display->outbox.front().at)) {
            const Bytes data = this->display->outbox.front().data;
            this->display->outbox.pop_front();
            this->notify(data);
        }
        this->run_timeouts();
        this->loop();
    }

    std::vector<Event> events_;
    uint16_t link_id_{0};
};

static bool scanning() {
    return esp32_ble_tracker::tracker.scanning;
}

static void test_plain_nordic_uart() {
    Bridge bridge;
    Cgo600 display;
    check(bridge.status.state == "searching" && scanning(), "a new block searches");
    check(bridge.join("CGO600", display), "a bike with a known name is taken");
    check(bridge.status.state == "handshake" && !scanning(), "the scan is off during the setup");
    bridge.run(3000);
    check(bridge.status.state == "connected" && !scanning(), "the scan stays off with every bike connected");
    check(bridge.battery.state == 57 && bridge.speed.state == 20 && bridge.odometer.state == 1234.5f, "CGO600 values");
    check(bridge.serial.state == "SN1" && bridge.firmware.state == "V2", "CGO600 serial number and firmware");
    check(bridge.closes == 0 && !display.with_response.back(), "CGO600 is written without response");
    bridge.disconnect();
    bridge.run(300);
    check(bridge.status.state == "searching" && scanning(), "searches again after a disconnect");
    check(bridge.speed.state == 0 && bridge.battery.state == 57, "only the speed drops when the bike leaves");
}

static void test_plain_king_meter() {
    Bridge bridge;
    KingMeter display;
    bridge.join("Longtail Duo", display);
    bridge.run(3000);
    check(bridge.battery.state == 57 && bridge.speed.state == 20 && bridge.firmware.state == "1.2.3",
          "King Meter values");
    check(display.writes.front()[0] == 0x62, "a Longtail Duo is not offered encryption first");
}

static void test_king_meter_encryption_rejected() {
    Bridge bridge;
    KingMeter display;
    display.crc_low_first = true;
    display.rejects_handshake = true;
    bridge.join("CGO800S", display);
    bridge.run(1500);
    check(display.writes.front()[4] == protocol::KEY_HANDSHAKE_RANDOM, "a CGO800 is offered encryption first");
    check(bridge.battery.state == 57, "a rejected handshake continues unencrypted right away");
    check(display.with_response.front() && !display.with_response.back(),
          "only the handshake is written with response");
}

static void test_king_meter_encrypted(size_t mtu) {
    Bridge bridge;
    KingMeter display;
    display.crc_low_first = true;
    display.needs_encryption = true;
    display.mtu = mtu;
    bridge.join("CGO800 Plus", display);
    bridge.run(3000);
    check(bridge.battery.state == 57 && bridge.serial.state == "SN1" && bridge.closes == 0,
          mtu < 25 ? "encrypted King Meter session over small notifications" : "encrypted King Meter session");
    check(display.writes.back()[0] == 0xA5 && display.with_response.back(),
          "encrypted packets are written with response");
}

// Every plain request gets an error, also those sent before the handshake.
static void test_nordic_uart_encrypted_after_error(uint32_t latency) {
    Bridge bridge;
    Cgo600 display;
    display.needs_encryption = true;
    display.latency = latency;
    bridge.join("CGO600 PLUS", display);
    bridge.run(6000);
    check(bridge.battery.state == 57 && bridge.closes == 0,
          latency > 150 ? "CGO600 variant encrypts after late errors" : "CGO600 variant encrypts after an error");
    check(bridge.serial.state == "SN1" && bridge.firmware.state == "V2", "the serial number is asked again encrypted");
    const auto handshake = std::find_if(display.writes.begin(), display.writes.end(),
                                        [](const Bytes &w) { return w[2] == protocol::KEY_HANDSHAKE_RANDOM; });
    check(std::all_of(handshake, display.writes.end(),
                      [](const Bytes &w) {
                          return w[0] == 0xA5 || w[2] == protocol::KEY_HANDSHAKE_RANDOM ||
                                 w[2] == protocol::KEY_HANDSHAKE_IV;
                      }),
          "no plain request follows the handshake");
    if (latency < 150)
        check(handshake - display.writes.begin() == 1, "the requests still queued are dropped");
}

static void test_nordic_uart_encrypted_after_silence() {
    Bridge bridge;
    Cgo600 display;
    display.silent_unencrypted = true;
    bridge.join("CGO600 PLUS", display);
    bridge.run(9000);
    check(bridge.battery.state == 57 && bridge.closes == 0, "a silent CGO600 variant gets the handshake");
}

static void test_nordic_uart_legacy_requests() {
    Bridge bridge;
    Cgo600 display;
    display.legacy_only = true;
    bridge.join("CGO600", display);
    bridge.run(4000);
    check(!bridge.battery.has_state(), "an older CGO600 ignores the new request");
    bridge.run(5000);
    check(bridge.battery.state == 57 && bridge.closes == 0, "a silent CGO600 gets the older requests");
}

// The name picks a profile with the wrong CRC order.
static void test_king_meter_other_crc_order(uint32_t poll_interval) {
    Bridge bridge;
    bridge.set_poll_interval(poll_interval);
    KingMeter display;
    display.crc_low_first = true;
    bridge.join("AGOX", display);
    bridge.run(28000);
    check(bridge.battery.state == 57 && bridge.closes == 0,
          poll_interval > 1000 ? "the other CRC order is tried with slow polls" : "the other CRC order is tried");
}

static void test_king_meter_encrypted_after_silence(uint32_t poll_interval) {
    Bridge bridge;
    bridge.set_poll_interval(poll_interval);
    KingMeter display;
    display.silent_unencrypted = true;
    bridge.join("AGOX", display);
    bridge.run(28000);
    check(bridge.battery.state == 57 && bridge.closes == 0, poll_interval > 1000
                                                                ? "a silent display gets the handshake with slow polls"
                                                                : "a silent King Meter display gets the handshake");
}

static void test_king_meter_errors() {
    Bridge bridge;
    KingMeter display;
    display.needs_encryption = true;
    display.rejects_handshake = true;
    bridge.join("AGOX", display);
    bridge.run(10000);
    check(bridge.closes == 1, "repeated errors reconnect");
}

static void test_data_watchdog() {
    {
        Bridge bridge;
        KingMeter display;
        display.silent = true;
        bridge.join("AGOX", display);
        bridge.run(29000);
        check(bridge.closes == 0, "a silent display gets time for the fallbacks");
        bridge.run(3000);
        check(bridge.closes == 1 && scanning(), "a display that stays silent is dropped");
    }
    {
        Bridge bridge;
        KingMeter display;
        bridge.join("AGOX", display);
        bridge.run(3000);
        display.silent = true;
        bridge.run(13000);
        check(bridge.closes == 0, "a short silence is survived");
        bridge.run(4000);
        check(bridge.closes == 1, "a display that goes quiet is dropped");
    }
    {
        Bridge bridge;
        bridge.set_poll_interval(10000);
        KingMeter display;
        bridge.join("AGOX", display);
        bridge.run(12000);
        display.drop_replies = 1;
        bridge.run(30000);
        check(display.drop_replies == 0 && bridge.closes == 0, "one lost reply is survived with slow polls");
    }
}

static void test_setup_timeout() {
    Bridge bridge;
    Cgo600 display;
    display.discovery_delay = NEVER;
    bridge.find("CGO600", display);
    bridge.run(19000);
    check(bridge.status.state == "connecting" && !scanning(), "the scan waits for a slow setup");
    bridge.run(2000);
    check(bridge.closes == 1 && bridge.status.state == "searching" && scanning(), "a setup that hangs is given up");
    display.discovery_delay = 200;
    check(bridge.join("CGO600", display), "the next attempt works");
    bridge.run(25000);
    check(bridge.closes == 1 && bridge.status.state == "connected", "the timeout does not outlive the setup");
}

// The stack cannot cancel an open: the client has to wait for its result.
static void test_open_takes_too_long() {
    for (const int status : {ESP_GATT_OK, 0x85}) {
        Bridge bridge;
        Cgo600 display;
        display.open_delay = 30000;
        display.open_status = status;
        bridge.find("CGO600", display);
        bridge.run(25000);
        check(bridge.closes == 0 && !scanning(), "an open that hangs cannot be closed yet");
        bridge.run(6000);
        check(bridge.status.state == "searching" && scanning(), "the search goes on after a late open");
        check(bridge.closes == (status == ESP_GATT_OK ? 1u : 0u), "a link that opens too late is closed");
    }
}

static void test_open_fails() {
    Bridge bridge;
    Cgo600 display;
    display.open_status = 0x85;
    bridge.find("CGO600", display);
    check(bridge.status.state == "connecting", "a found bike is connected to");
    bridge.run(500);
    check(bridge.status.state == "searching" && scanning(), "searches again after a failed open");
    display.open_status = ESP_GATT_OK;
    check(bridge.join("CGO600", display), "the next attempt connects");
}

static void test_open_refused() {
    Bridge bridge;
    Cgo600 display;
    display.open_refused = true;
    bridge.find("CGO600", display);
    bridge.run(100);
    check(bridge.status.state == "searching" && scanning(), "an open that is refused leaves the scan on");
    display.open_refused = false;
    check(bridge.join("CGO600", display), "the next attempt connects");
}

// A bike that rides off: the stack reports the lost link, then closes it.
static void test_lost_link() {
    Bridge bridge;
    KingMeter display;
    display.crc_low_first = true;
    display.needs_encryption = true;
    bridge.join("CGO800 Plus", display);
    bridge.run(3000);
    check(bridge.battery.state == 57 && bridge.encrypted(), "connected before the link is lost");
    const size_t writes = display.writes.size();
    bridge.lose_link(2000);
    bridge.run(1000);
    check(!bridge.encrypted() && bridge.speed.state == 0, "a lost link ends the session at once");
    check(display.writes.size() == writes && !scanning(), "nothing is written or scanned until the link is closed");
    bridge.light.turn_on();
    check(!bridge.light.state, "the light does not switch without a link");
    bridge.run(1500);
    check(bridge.status.state == "searching" && scanning(), "searches again once the link is closed");
    display.fields[0x0F] = {42};
    bridge.join("CGO800 Plus", display);
    bridge.run(3000);
    check(bridge.battery.state == 42 && display.connections == 2, "a new session starts when the bike is back");

    bridge.lose_link(NEVER);
    bridge.run(11000);
    check(bridge.status.state == "searching" && scanning(), "searches again when the close never comes");
}

// The stack reports the end of a closed link when the next one may be on its way.
static void test_late_disconnect() {
    Bridge bridge;
    Cgo600 display;
    bridge.join("CGO600", display);
    bridge.run(3000);
    bridge.disconnect();
    while (bridge.status.state != "searching")
        bridge.run(10);
    display.discovery_delay = NEVER;
    bridge.find("CGO600", display);
    bridge.run(1000);
    check(bridge.status.state == "connecting" && !scanning(), "a late disconnect leaves the next setup alone");
    bridge.run(20000);
    check(bridge.closes == 2 && scanning(), "and its timeout");
}

static void test_link_lost_during_setup() {
    for (const uint32_t after : {200, 320, 340}) {
        Bridge bridge;
        Cgo600 display;
        bridge.find("CGO600", display);
        bridge.run(after);
        bridge.lose_link();
        bridge.run(500);
        check(bridge.status.state == "searching" && scanning(), "searches again when the setup breaks off");
        check(bridge.join("CGO600", display), "the bike can be connected again");
        bridge.run(3000);
        check(bridge.battery.state == 57, "and is polled");
    }
}

static void test_subscription() {
    {
        Bridge bridge;
        Cgo600 display;
        display.confirm_delay = 700;
        bridge.join("CGO600", display);
        bridge.run(600);
        check(display.writes.empty(), "nothing is asked before the subscription is confirmed");
        bridge.run(2500);
        check(bridge.battery.state == 57, "a late confirmation is waited for");
    }
    {
        Bridge bridge;
        Cgo600 display;
        display.confirm_delay = NEVER;
        bridge.join("CGO600", display);
        bridge.run(4000);
        check(bridge.battery.state == 57, "a missing confirmation does not block the bike");
    }
    {
        Bridge bridge;
        Cgo600 display;
        display.confirm_delay = NEVER;
        bridge.join("CGO600", display);
        esp_ble_gattc_cb_param_t param{};
        param.write = {CONFIG_HANDLE + 1, ESP_GATT_OK};
        bridge.gattc_event_handler(ESP_GATTC_WRITE_DESCR_EVT, bridge.get_gattc_if(), &param);
        bridge.run(700);
        check(display.writes.empty(), "another descriptor does not confirm the subscription");
    }
    {
        Bridge bridge;
        Cgo600 display;
        display.subscribe_status = 0x85;
        bridge.find("CGO600", display);
        bridge.run(1000);
        check(bridge.closes == 1 && scanning() && display.writes.empty(), "a refused subscription reconnects");
    }
}

static void test_unknown_service() {
    Bridge bridge;
    Cgo600 display;
    display.service.uuid.text = "0000180a-0000-1000-8000-00805f9b34fb";
    bridge.see("CGO600");
    bridge.display = &display;
    bridge.run(1000);
    check(bridge.closes == 1 && scanning() && display.writes.empty(), "a bike without a known service is let go");
}

static void test_write_needs_response() {
    Bridge bridge;
    Cgo600 display;
    display.needs_response = true;
    bridge.join("CGO600", display);
    bridge.run(3000);
    check(bridge.battery.state == 57 && display.with_response.front(), "a refused write is repeated with response");
}

// Its name picks how a bike is spoken to, also when it leaves the name out.
static void test_known_bike_without_name() {
    Bridge bridge;
    KingMeter display;
    display.crc_low_first = true;
    display.needs_encryption = true;
    bridge.join("CGO800 Plus", display);
    bridge.run(3000);
    bridge.lose_link();
    bridge.run(500);
    display.fields[0x0F] = {42};
    check(bridge.join("", display), "a known bike is recognised without its name");
    bridge.run(3000);
    check(bridge.battery.state == 42, "and is spoken to as before");
}

// The values from flash are known, so only the handshake asks for them again.
static void test_static_fields_after_handshake() {
    {
        Bridge bridge;
        KingMeter display;
        bridge.join("AGOX", display);
        bridge.run(3000);
        bridge.disconnect();
        bridge.run(300);
    }
    Bridge rebooted;
    KingMeter display;
    display.needs_encryption = true;
    display.fields[0x04] = {1, 2, 4};
    check(rebooted.firmware.state == "1.2.3", "the firmware version survives a reboot");
    rebooted.join("AGOX", display);
    rebooted.run(5000);
    check(rebooted.encrypted() && rebooted.firmware.state == "1.2.4", "a new firmware version is noticed");
}

static void test_power() {
    Bridge bridge;
    Cgo600 display;
    display.fields[protocol::FIELD_POWER] = {0x00, 0xFA};
    bridge.join("CGO600", display);
    bridge.run(4000);
    check(bridge.power.state == 250, "a CGO600 that knows its power is polled for it");
    display.fields[protocol::FIELD_POWER] = {0x01, 0x2C};
    bridge.run(2000);
    check(bridge.power.state == 300, "the power is kept up to date");
    bridge.lose_link();
    bridge.run(500);
    check(bridge.power.state == 0, "the power drops when the bike leaves");
    display.fields.erase(protocol::FIELD_POWER);
    display.requests.clear();
    bridge.join("CGO600", display);
    bridge.run(4000);
    check(display.got_request({0x52, 0x0B, 0x07}) && !display.got_request({0x52, 0x0C, 0x07}),
          "a power from an earlier connection does not count as an answer");
}

// A display that missed the first request is asked again, a few times.
static void test_static_fields_retry() {
    Bridge bridge;
    KingMeter display;
    display.drop_replies = 1;
    bridge.join("AGOX", display);
    bridge.run(5000);
    check(bridge.battery.state == 57 && bridge.firmware.state.empty(), "the first request got lost");
    bridge.run(13000);
    check(bridge.firmware.state == "1.2.3", "the missing fields are asked again");
}

static void test_flash_while_connected() {
    test::flash.clear();
    Bridge bridge;
    KingMeter display;
    bridge.join("AGOX", display);
    bridge.run(301000);
    check(!test::flash.empty(), "the last values are also stored during a long connection");
}

// Two blocks may both see the bike before either is connected.
static void test_two_bikes_at_once() {
    Bridge first, second;
    Cgo600 one;
    KingMeter two;
    first.find("CGO600", one);
    second.find("AGOX", two, 0xA4C138000002);
    Bridge::run(200);
    check(one.connections == 1 && two.connections == 0, "one bike connects at a time");
    Bridge::run(4000);
    check(first.battery.state == 57 && second.battery.state == 57 && !scanning(), "both get their turn");
}

static void test_light() {
    Bridge bridge;
    Cgo600 display;
    bridge.light.turn_on();
    check(!bridge.light.state, "the light does not switch without a bike");
    bridge.join("CGO600", display);
    bridge.run(2000);
    // The bike applies the change late: its reports still say off.
    display.ignores_writes = true;
    bridge.light.turn_on();
    check(bridge.light.state, "the light switches at once");
    bridge.run(1500);
    check(bridge.light.state, "reports from before the change are skipped");
    bridge.run(2000);
    check(!bridge.light.state, "a bike that ignores the command wins in the end");
    display.ignores_writes = false;
    bridge.light.turn_on();
    bridge.run(4000);
    check(bridge.light.state && display.fields[protocol::FIELD_LIGHT] == Bytes{1}, "the bike confirms the light");

    bridge.set_poll_interval(10000);
    bridge.run(11000);
    display.requests.clear();
    bridge.light.turn_off();
    bridge.run(500);
    check(display.requests.size() == 2, "a poll follows a light command at once");
}

static void test_clear_trip_and_clock() {
    time::RealTimeClock clock;
    {
        Bridge bridge;
        bridge.set_time(&clock);
        KingMeter display;
        bridge.join("Longtail Duo", display);
        bridge.run(3000);
        check(!display.got_request({0x63, 0x00, 0x0A}), "no clock without a valid time");
        clock.value = {49, 38, 16, 14, 11, 2026};
        bridge.run(1000);
        check(display.got_request({0x63, 0x00, 0x0A, 0x01, 0x3C, 0x07, 0x02, 0x1A, 0x0B, 0x0E, 0x10, 0x26, 0x31}),
              "the clock is set");
        const auto clocks = [&display] {
            return std::count_if(display.requests.begin(), display.requests.end(),
                                 [](const Bytes &r) { return r[0] == 0x63 && r[4] == 0x3C; });
        };
        bridge.run(5000);
        check(clocks() == 1, "the clock is set once per connection");
        bridge.lose_link();
        bridge.run(500);
        bridge.join("Longtail Duo", display);
        bridge.run(3000);
        check(clocks() == 2, "and again on the next one");
        bridge.clear_trip_button.press();
        bridge.run(500);
        check(display.got_request({0x63, 0x00, 0x04, 0x01, 0x2D, 0x01, 0x01, 0x63, 0xE8, 0x45}), "the trip is cleared");
    }
    {
        Bridge bridge;
        bridge.set_time(&clock);
        Cgo600 display;
        bridge.join("CGO600", display);
        bridge.run(3000);
        bridge.clear_trip_button.press();
        bridge.run(500);
        check(!display.got_request({0x63}), "a CGO600 gets no clear trip and no clock");
    }
}

static void test_bike_selection() {
    Bridge first, second;
    Cgo600 display;
    check(!first.see("Chicago 5"), "an unrelated name is ignored");
    check(!first.see("", Bridge::ADDRESS, {display.service.uuid}), "an unknown bike without a name is ignored");
    first.join("cgo600", display);
    check(!second.see("CGO600"), "a bike another block holds is ignored");
    check(!first.see("CGO600", 0xA4C138000002) && first.status.state == "handshake",
          "a block with a bike leaves the next one to the others");
    check(second.see("CGO600", 0xA4C138000002), "a second bike is taken by the other block");
    first.disconnect();
    Bridge::run(300);
    check(!first.see(""), "a bike without a name and service is ignored");
    check(first.see("", Bridge::ADDRESS, {display.service.uuid}), "a known bike is recognised without its name");

    Bridge picky;
    picky.set_mac_address(0xA4C138000003);
    check(!picky.see("CGO600", 0xA4C138000004), "another bike than mac_address is ignored");
    check(picky.see("CGO600", 0xA4C138000003), "the bike of mac_address is taken");
}

static void test_known_bikes() {
    Bridge bridge;
    Cgo600 display;
    const auto leave = [&bridge] {
        bridge.lose_link();
        bridge.run(500);
    };
    for (uint64_t address = 1; address <= 5; address++) {
        check(bridge.join("CGO600", display, address), "every bike connects");
        leave();
    }
    check(!bridge.find("", display, 1), "the bike known the longest is forgotten");
    for (uint64_t address = 2; address <= 5; address++) {
        check(bridge.join("", display, address), "the last four are known");
        leave();
    }

    KingMeter renamed;
    bridge.join("CGO800 Plus", renamed, 5);
    leave();
    renamed.writes.clear();
    bridge.join("", renamed, 5);
    bridge.run(500);
    check(renamed.writes.front()[4] == protocol::KEY_HANDSHAKE_RANDOM, "the latest name of a bike counts");
}

static void test_two_bikes_share_the_scan() {
    Bridge first, second;
    Cgo600 one;
    KingMeter two;
    first.join("CGO600", one);
    check(!scanning(), "the scan is off while the first bike is set up");
    first.run(2000);
    check(scanning(), "the scan runs for the bike still missing");
    second.join("AGOX", two, 0xA4C138000002);
    check(!scanning(), "the scan is off while the second bike is set up");
    second.run(2000);
    check(!scanning(), "the scan is off with both connected");
    first.disconnect();
    first.run(300);
    check(scanning(), "the scan runs again when one leaves");
    check(second.battery.state == 57 && first.battery.state == 57, "both bikes report");
}

static void test_last_state() {
    test::flash.clear();
    {
        Bridge bridge;
        Cgo600 display;
        bridge.join("CGO600", display);
        bridge.run(3000);
        bridge.lose_link();
        bridge.run(300);
    }
    Bridge rebooted;
    check(rebooted.battery.state == 57 && rebooted.odometer.state == 1234.5f && rebooted.serial.state == "SN1",
          "the last values survive a reboot");
    check(rebooted.speed.state == 0, "the speed does not");

    // Another version of the component may have stored something else.
    for (auto &entry : test::flash)
        entry.second[0] ^= 0xFF;
    Bridge upgraded;
    check(!upgraded.battery.has_state(), "values of another layout are not restored");
}

// A stray header claims more bytes than follow it.
static void test_stray_header() {
    Bridge bridge;
    KingMeter display;
    bridge.join("AGOX", display);
    bridge.run(3000);
    display.fields[0x0F] = {56};
    bridge.notify({0x62, 0x00, 0xF0, 0x01});
    bridge.run(3000);
    check(bridge.battery.state == 56, "a stray header does not hold back the frames after it");

    KingMeter encrypted;
    encrypted.crc_low_first = true;
    encrypted.needs_encryption = true;
    Bridge other;
    other.join("CGO800 Plus", encrypted, 0xA4C138000002);
    other.run(3000);
    encrypted.fields[0x0F] = {55};
    other.notify({0xA5, 0x80, 0xF0, 0x00});
    other.run(3000);
    check(other.battery.state == 55, "nor does the header of a packet");
}

// Names that end in _D are written with response, whatever their profile.
static void test_write_type_by_name() {
    for (const char *name : {"Longtail Duo", "Longtail Duo_D"}) {
        Bridge bridge;
        KingMeter display;
        bridge.join(name, display);
        bridge.run(2000);
        check(display.with_response.back() == (strlen(name) > 12), "the name picks the type of write");
    }
}

// What one connection learned says nothing about the next.
static void test_second_connection_starts_over() {
    Bridge bridge;
    KingMeter display;
    bridge.join("AGOX", display);
    bridge.run(3000);
    bridge.lose_link();
    bridge.run(500);
    display.silent_unencrypted = true;
    display.fields[0x0F] = {42};
    bridge.join("AGOX", display);
    bridge.run(12000);
    check(bridge.battery.state == 42, "the fallbacks work again on the next connection");
}

static void test_other_layout_on_every_connection() {
    Bridge bridge;
    KingMeter display;
    display.crc_low_first = true;
    for (const uint8_t battery : {57, 42}) {
        display.fields[0x0F] = {battery};
        bridge.join("AGOX", display);
        bridge.run(15000);
        check(bridge.battery.state == battery, "every connection can try the other layout");
        bridge.lose_link();
        bridge.run(500);
    }
}

static void test_errors_count_per_connection() {
    Bridge bridge;
    KingMeter display;
    display.needs_encryption = true;
    display.rejects_handshake = true;
    bridge.join("AGOX", display);
    bridge.run(1500);
    bridge.lose_link();
    bridge.run(500);
    display.needs_encryption = display.rejects_handshake = false;
    display.silent_unencrypted = true;
    bridge.join("AGOX", display);
    bridge.run(12000);
    check(bridge.battery.state == 57, "earlier errors do not keep a silent display from the handshake");
}

static void test_newer_requests_on_every_connection() {
    Bridge bridge;
    Cgo600 display;
    display.legacy_only = true;
    bridge.join("CGO600", display);
    bridge.run(9000);
    bridge.lose_link();
    bridge.run(500);
    display.legacy_only = false;
    display.requests.clear();
    bridge.join("CGO600", display);
    bridge.run(3000);
    check(display.got_request({0x52, 0x0B, 0x07}), "a CGO600 is asked the newer way first on every connection");
}

static void test_queue_ends_with_the_link() {
    Bridge bridge;
    Cgo600 display;
    bridge.join("CGO600", display);
    bridge.run(3000);
    bridge.light.turn_on();
    bridge.lose_link();
    bridge.run(500);
    bridge.join("CGO600", display);
    bridge.run(3000);
    check(display.fields[protocol::FIELD_LIGHT] == Bytes{0}, "a command from before the link was lost is not sent");
}

// Counts the reads of the firmware version, which no poll asks for.
static void test_static_fields_asked_once_per_step() {
    Bridge bridge;
    KingMeter display;
    display.silent = true;
    bridge.join("AGOX", display);
    bridge.run(13000);
    const auto reads = std::count_if(display.writes.begin(), display.writes.end(),
                                     [](const Bytes &w) { return w[0] == 0x62 && w[4] == 0x04; });
    check(reads == 3, "asked at the start, after the handshake and in the other layout");
}

static void test_nothing_plain_during_handshake() {
    Bridge bridge;
    KingMeter display;
    display.silent_unencrypted = true;
    display.latency = 800;
    bridge.join("AGOX", display);
    const auto is_handshake = [](const Bytes &w) {
        return w[4] == protocol::KEY_HANDSHAKE_RANDOM || w[4] == protocol::KEY_HANDSHAKE_IV;
    };
    for (unsigned i = 0; i < 1000 && (display.writes.empty() || !is_handshake(display.writes.back())); i++)
        bridge.run(10);
    bridge.light.turn_on();
    check(!bridge.light.state, "the light waits for the handshake");
    bridge.clear_trip_button.press();
    bridge.run(4000);
    const auto start = std::find_if(display.writes.begin(), display.writes.end(), is_handshake);
    check(bridge.encrypted() &&
              std::all_of(start, display.writes.end(), [&](const Bytes &w) { return w[0] == 0xA5 || is_handshake(w); }),
          "nothing goes out in plain text during the handshake");
}

// Whatever a display or an impostor sends, the hub stays within its buffers;
// the sanitizers of tests/run.sh watch.
static void test_random_notifications() {
    std::mt19937 random(1);
    const auto below = [&random](uint32_t limit) { return (uint32_t) (random() % limit); };
    static const char *const NAMES[] = {"CGO600", "CGO600 PLUS", "CGO800", "AGOX_D"};
    static const uint8_t TYPES[] = {0x52, 0x57, 0x62, 0x63, 0xA5, 'A'};
    for (unsigned round = 0; round < 120; round++) {
        Bridge bridge;
        Display display(round % 4 >= 2);
        // A third of the rounds send it inside an encrypted session.
        const bool encrypted = round % 3 == 0 && round % 4 != 0;
        display.needs_encryption = encrypted;
        display.crc_low_first = true;
        bridge.join(NAMES[round % 4], display);
        if (encrypted) {
            bridge.run(3000);
            check(bridge.encrypted(), "the random data goes through an encrypted session");
        }
        display.silent = true;
        for (unsigned i = 0; i < 200 && bridge.connected(); i++) {
            Bytes data(1 + below(300));
            for (auto &byte : data)
                byte = (uint8_t) random();
            data[0] = TYPES[below(sizeof(TYPES))];
            if (data.size() > 6) {
                switch (below(4)) {
                    case 0:  // a valid frame around random entries
                        if (display.king_meter) {
                            data.resize(std::min<size_t>(data.size(), 250));
                            data[0] = 0x62;
                            data[1] = 0x00;
                            data[2] = (uint8_t) (data.size() - 3);
                        } else {
                            data.resize(std::min<size_t>(data.size(), 250));
                            data[0] = 0x52;
                            data[1] = (uint8_t) (data.size() - 2);
                        }
                        data = Display::finish(data);
                        break;
                    case 1:  // a handshake reply
                        if (display.king_meter) {
                            data[4] = below(2) ? 0xD8 : 0xD2;
                            data[5] = 0x10;
                        } else {
                            data[2] = below(2) ? 0xD8 : 0xD2;
                            data[3] = 0x10;
                        }
                        break;
                    default:
                        break;
                }
            }
            if (encrypted && data.size() <= 250) {
                display.send_frame(data);
                bridge.run(100);
            } else {
                bridge.notify(data);
            }
            bridge.run(10 * below(10));
        }
        check(bridge.battery.state <= 100 && bridge.odometer.state <= 1000000, "random data gives no absurd values");
    }
}

int main(int argc, char **argv) {
    test::verbose = argc > 1 && strcmp(argv[1], "-v") == 0;
    const auto run = [](const char *name, const std::function<void()> &test_case) {
        if (test::verbose)
            printf("=== %s\n", name);
        test::flash.clear();
        test_case();
    };
#define RUN(call) run(#call, [] { call; })
    RUN(test_plain_nordic_uart());
    RUN(test_plain_king_meter());
    RUN(test_king_meter_encryption_rejected());
    RUN(test_king_meter_encrypted(244));
    RUN(test_king_meter_encrypted(20));
    RUN(test_nordic_uart_encrypted_after_error(60));
    RUN(test_nordic_uart_encrypted_after_error(250));
    RUN(test_nordic_uart_encrypted_after_silence());
    RUN(test_nordic_uart_legacy_requests());
    RUN(test_king_meter_other_crc_order(1000));
    RUN(test_king_meter_other_crc_order(10000));
    RUN(test_king_meter_encrypted_after_silence(1000));
    RUN(test_king_meter_encrypted_after_silence(10000));
    RUN(test_king_meter_errors());
    RUN(test_data_watchdog());
    RUN(test_setup_timeout());
    RUN(test_open_takes_too_long());
    RUN(test_open_fails());
    RUN(test_open_refused());
    RUN(test_lost_link());
    RUN(test_late_disconnect());
    RUN(test_link_lost_during_setup());
    RUN(test_subscription());
    RUN(test_unknown_service());
    RUN(test_write_needs_response());
    RUN(test_known_bike_without_name());
    RUN(test_static_fields_after_handshake());
    RUN(test_static_fields_retry());
    RUN(test_power());
    RUN(test_flash_while_connected());
    RUN(test_two_bikes_at_once());
    RUN(test_light());
    RUN(test_clear_trip_and_clock());
    RUN(test_bike_selection());
    RUN(test_known_bikes());
    RUN(test_two_bikes_share_the_scan());
    RUN(test_last_state());
    RUN(test_stray_header());
    RUN(test_write_type_by_name());
    RUN(test_second_connection_starts_over());
    RUN(test_other_layout_on_every_connection());
    RUN(test_errors_count_per_connection());
    RUN(test_newer_requests_on_every_connection());
    RUN(test_queue_ends_with_the_link());
    RUN(test_static_fields_asked_once_per_step());
    RUN(test_nothing_plain_during_handshake());
    RUN(test_random_notifications());
#undef RUN
    if (failures == 0)
        printf("All hub tests passed\n");
    return failures == 0 ? 0 : 1;
}
