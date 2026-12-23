#pragma once

#ifdef USE_ESP32

#include <string>
#include <vector>

#include "esphome/components/esp32_ble_client/ble_client_base.h"
#include "esphome/components/esp32_ble_tracker/esp32_ble_tracker.h"
#include "esphome/components/switch/switch.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"
#ifdef USE_BUTTON
#include "esphome/components/button/button.h"
#endif
#ifdef USE_TIME
#include "esphome/components/time/real_time_clock.h"
#endif
#include "bike_entities.h"
#include "crypto.h"
#include "handshake.h"
#include "protocol.h"
#include "scan_coordinator.h"
#include "write_queue.h"

namespace esphome::tenways {

namespace espbt = esphome::esp32_ble_tracker;

// BLE client for one Tenways display. Unlike the stock ble_client it needs no
// MAC address: it connects to the first advertiser whose name contains one of
// device_names and that no other block holds. A bike it found that way is also
// recognised when it later advertises its service without a name. The transport
// follows from the services: Nordic UART (CGO600 family) or King Meter (newer
// Tenways displays).
class TenwaysComponent : public esp32_ble_client::BLEClientBase, public BikeEntities, public bike_scan_v2::ScanUser {
 public:
    void setup() override;
    void loop() override;
    void dump_config() override;
    bool parse_device(const espbt::ESPBTDevice &device) override;
    bool gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                             esp_ble_gattc_cb_param_t *param) override;
    void set_state(espbt::ClientState state) override;
    void connect() override;
    void gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) override;
    // Searching; the coordinator does not ask while the bike is being set up.
    bool needs_scan() const override { return this->phase_ == Phase::IDLE; }

    // Key of this bike's state in flash; the block's id.
    void set_storage_key(const std::string &key) { this->storage_key_ = key; }
    void set_device_names(const std::vector<std::string> &names) { this->device_names_ = names; }
    // Narrows the name match down to one bike.
    void set_mac_address(uint64_t address) { this->only_address_ = address; }
    void set_poll_interval(uint32_t ms) { this->poll_interval_ms_ = ms; }

#ifdef USE_TIME
    void set_time(time::RealTimeClock *time) { this->time_ = time; }
#endif

    // Called by the light switch. Returns false when the bike is not connected.
    bool set_light(bool on);
    // Called by the clear trip button: resets the trip distance and duration
    // and the maximum and average speed on the bike. King Meter only.
    void clear_trip();

 protected:
    enum class Phase : uint8_t { IDLE, HANDSHAKE, POLLING };
    enum class Transport : uint8_t { NONE, NUS, KING_METER };

    // A bike this block matched by name since boot.
    struct KnownBike {
        uint64_t address{0};  // 0: unused
        std::string name;
    };

    const KnownBike *match_(const espbt::ESPBTDevice &device);
    bool claimed_by_other_(uint64_t address) const;
    void handle_frames_(const uint8_t *data, size_t len);
    void on_services_ready_();
    void log_services_();
    void log_bytes_(const char *what, uint16_t handle, const uint8_t *data, size_t len, bool debug);
    void log_km_summary_();
    void run_handshake_(uint32_t now);
    bool write_with_response_() const;
    bool write_(const uint8_t *data, size_t len);
    void flush_tx_(uint32_t now);
    bool static_fields_missing_() const;
    bool send_frame_(const uint8_t *frame, size_t len);
    bool write_km_read_(const uint8_t *keys, uint8_t count);
    void finish_handshake_(uint32_t now);
    bool is_nus_variant_() const;
    bool name_wants_response_() const;
    void start_encryption_(uint32_t now);
    void after_handshake_(uint32_t now);
    bool encryption_pending_(uint32_t now);
    bool handle_handshake_reply_(const uint8_t *data, size_t len);
    void handle_notification_(const uint8_t *data, size_t len);
    void handle_packets_(const uint8_t *data, size_t len);
    void handle_at_reply_(const uint8_t *data, size_t len);
    void try_fallbacks_(uint32_t now);
    void set_km_profile_(const protocol::km::Profile &profile);
    bool write_nus_read_(const uint8_t *fields, uint8_t count);
    void request_static_fields_(uint32_t now);
    void poll_();
#ifdef USE_TIME
    void sync_clock_();
#endif
    void reset_session_();
    void restore_last_state_();
    void save_last_state_();
    void update_ble_status_();

    // Every bike block, so blocks never connect to the same bike.
    static std::vector<TenwaysComponent *> instances_;

    std::string storage_key_;
    std::vector<std::string> device_names_;
    uint64_t only_address_{0};  // 0: any bike with a matching name
    // Name of the bike being connected; picks how it is spoken to.
    std::string bike_name_;
    // The oldest is replaced first.
    static constexpr size_t MAX_KNOWN_BIKES = 4;
    KnownBike known_bikes_[MAX_KNOWN_BIKES];
    uint8_t next_known_bike_{0};
    uint32_t poll_interval_ms_{1000};

    Phase phase_{Phase::IDLE};
    Transport transport_{Transport::NONE};
    uint32_t next_step_at_{0};
    uint32_t connect_started_ms_{0};
    bool got_data_{false};
    uint32_t last_poll_{0};
    uint32_t last_static_request_{0};
    // Handshake waits until the bike confirms the notification subscription.
    uint16_t cccd_handle_{0};
    bool cccd_confirmed_{false};
    uint32_t cccd_deadline_{0};
    // Per-connection traffic; King Meter displays log it as a periodic summary.
    struct LinkStats {
        uint32_t requests{0};
        uint32_t notifications{0};
        uint32_t notification_bytes{0};
        uint32_t bad_crc{0};
        uint32_t unhandled{0};
        uint32_t at_replies{0};
        uint32_t undecryptable{0};
    };
    LinkStats link_stats_;
    const protocol::km::Profile *km_profile_{nullptr};
    // When the display was last given a new kind of request to answer.
    uint32_t fallback_from_ms_{0};
    // The other request layout was tried this connection.
    bool km_alternative_tried_{false};
    uint32_t last_km_summary_{0};
    protocol::Handshake handshake_;
    // Set once the bike answered a power read; it is then polled with the status.
    bool power_seen_{false};
    // A CGO600 that ignored the app's status read gets the older requests.
    bool nus_legacy_{false};
    uint8_t static_requests_{0};
    // When the bike last sent a valid frame; error replies do not count.
    uint32_t last_rx_ms_{0};
    uint32_t last_notification_ms_{0};
    WriteQueue write_queue_;
    // Models the app always writes with response: some by profile, and every
    // model whose name ends in _D.
    bool km_write_with_response_{false};
    protocol::Session enc_session_;
    // Puts encrypted packets back together from the notifications.
    protocol::PacketAssembler enc_packets_;
#ifdef USE_TIME
    time::RealTimeClock *time_{nullptr};
    // The clock is set once per connection, like the Tenways app does.
    bool clock_set_{false};
#endif
    uint16_t tx_handle_{0};
    uint16_t rx_handle_{0};

    protocol::BikeState state_;
    // Last known telemetry, kept in flash so Home Assistant shows it after a
    // reboot instead of nothing.
    struct LastState {
        uint32_t magic;
        protocol::BikeState state;
    };
    ESPPreferenceObject last_state_pref_;
    bool last_state_dirty_{false};
    uint32_t last_state_saved_ms_{0};
    protocol::FrameParser parser_;
    protocol::km::FrameParser km_parser_;
};

class TenwaysLightSwitch : public switch_::Switch, public Parented<TenwaysComponent> {
 protected:
    void write_state(bool state) override;
};

#ifdef USE_BUTTON
class TenwaysClearTripButton : public button::Button, public Parented<TenwaysComponent> {
 protected:
    void press_action() override { this->parent_->clear_trip(); }
};
#endif

}  // namespace esphome::tenways

#endif  // USE_ESP32
