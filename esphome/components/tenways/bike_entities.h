#pragma once

#ifdef USE_ESP32

#include "esphome/components/sensor/sensor.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "protocol.h"

namespace esphome::tenways {

// The Home Assistant entities of one bike.
class BikeEntities {
 public:
    void set_battery_sensor(sensor::Sensor *s) { this->battery_sensor_ = s; }
    void set_speed_sensor(sensor::Sensor *s) { this->speed_sensor_ = s; }
    void set_max_speed_sensor(sensor::Sensor *s) { this->max_speed_sensor_ = s; }
    void set_avg_speed_sensor(sensor::Sensor *s) { this->avg_speed_sensor_ = s; }
    void set_trip_distance_sensor(sensor::Sensor *s) { this->trip_distance_sensor_ = s; }
    void set_trip_duration_sensor(sensor::Sensor *s) { this->trip_duration_sensor_ = s; }
    void set_remaining_range_sensor(sensor::Sensor *s) { this->remaining_range_sensor_ = s; }
    void set_odometer_sensor(sensor::Sensor *s) { this->odometer_sensor_ = s; }
    void set_power_sensor(sensor::Sensor *s) { this->power_sensor_ = s; }
    void set_serial_number_text_sensor(text_sensor::TextSensor *s) { this->serial_number_text_sensor_ = s; }
    void set_firmware_version_text_sensor(text_sensor::TextSensor *s) { this->firmware_version_text_sensor_ = s; }
    void set_ble_status_text_sensor(text_sensor::TextSensor *s) { this->ble_status_text_sensor_ = s; }
    void set_light_switch(switch_::Switch *s) { this->light_switch_ = s; }

 protected:
    void log_entities_() const;
    // Publishes the values that are known and changed.
    void publish_state_(const protocol::BikeState &state);
    // status must be a literal: only a different one is published.
    void publish_ble_status_(const char *status);
    // The light was switched from Home Assistant. The bike applies that with a
    // delay, so its reports of the old state are ignored for a moment.
    void expect_light_(bool on);
    void forget_expected_light_() { this->light_pending_ = false; }

 private:
    void publish_light_(bool on);

    sensor::Sensor *battery_sensor_{nullptr};
    sensor::Sensor *speed_sensor_{nullptr};
    sensor::Sensor *max_speed_sensor_{nullptr};
    sensor::Sensor *avg_speed_sensor_{nullptr};
    sensor::Sensor *trip_distance_sensor_{nullptr};
    sensor::Sensor *trip_duration_sensor_{nullptr};
    sensor::Sensor *remaining_range_sensor_{nullptr};
    sensor::Sensor *odometer_sensor_{nullptr};
    sensor::Sensor *power_sensor_{nullptr};
    text_sensor::TextSensor *serial_number_text_sensor_{nullptr};
    text_sensor::TextSensor *firmware_version_text_sensor_{nullptr};
    text_sensor::TextSensor *ble_status_text_sensor_{nullptr};
    switch_::Switch *light_switch_{nullptr};

    const char *last_ble_status_{nullptr};
    bool light_pending_{false};
    bool light_pending_on_{false};
    uint32_t light_pending_until_{0};
};

}  // namespace esphome::tenways

#endif  // USE_ESP32
