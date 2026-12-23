#include "bike_entities.h"

#ifdef USE_ESP32

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::tenways {

static const char *const TAG = "tenways";

static constexpr uint32_t LIGHT_CONFIRM_WINDOW_MS = 2000;

static void publish_if_changed(sensor::Sensor *sensor, float value) {
    if (sensor == nullptr || value < 0)
        return;
    if (!sensor->has_state() || sensor->state != value)
        sensor->publish_state(value);
}

static void publish_if_changed(text_sensor::TextSensor *sensor, const char *value) {
    if (sensor != nullptr && value[0] != '\0' && sensor->state != value)
        sensor->publish_state(value);
}

void BikeEntities::log_entities_() const {
    LOG_SENSOR("  ", "Battery", this->battery_sensor_);
    LOG_SENSOR("  ", "Speed", this->speed_sensor_);
    LOG_SENSOR("  ", "Max speed", this->max_speed_sensor_);
    LOG_SENSOR("  ", "Avg speed", this->avg_speed_sensor_);
    LOG_SENSOR("  ", "Trip distance", this->trip_distance_sensor_);
    LOG_SENSOR("  ", "Trip duration", this->trip_duration_sensor_);
    LOG_SENSOR("  ", "Remaining range", this->remaining_range_sensor_);
    LOG_SENSOR("  ", "Odometer", this->odometer_sensor_);
    LOG_SENSOR("  ", "Power", this->power_sensor_);
    LOG_TEXT_SENSOR("  ", "Serial number", this->serial_number_text_sensor_);
    LOG_TEXT_SENSOR("  ", "Firmware version", this->firmware_version_text_sensor_);
    LOG_TEXT_SENSOR("  ", "BLE status", this->ble_status_text_sensor_);
    LOG_SWITCH("  ", "Light", this->light_switch_);
}

void BikeEntities::publish_state_(const protocol::BikeState &state) {
    publish_if_changed(this->battery_sensor_, state.battery);
    publish_if_changed(this->speed_sensor_, state.speed_kmh);
    publish_if_changed(this->max_speed_sensor_, state.max_speed_kmh);
    publish_if_changed(this->avg_speed_sensor_, state.avg_speed_kmh);
    publish_if_changed(this->trip_distance_sensor_, state.trip_distance_km);
    publish_if_changed(this->trip_duration_sensor_, state.trip_duration);
    publish_if_changed(this->remaining_range_sensor_, state.remaining_range_km);
    publish_if_changed(this->odometer_sensor_, state.odometer_km);
    publish_if_changed(this->power_sensor_, state.power_w);
    publish_if_changed(this->serial_number_text_sensor_, state.serial_number);
    publish_if_changed(this->firmware_version_text_sensor_, state.firmware);
    if (state.light_valid)
        this->publish_light_(state.light_on);
}

void BikeEntities::publish_light_(bool on) {
    if (this->light_switch_ == nullptr)
        return;
    if (this->light_pending_ &&
        (on == this->light_pending_on_ || (int32_t) (millis() - this->light_pending_until_) >= 0))
        this->light_pending_ = false;
    if (!this->light_pending_ && this->light_switch_->state != on)
        this->light_switch_->publish_state(on);
}

void BikeEntities::expect_light_(bool on) {
    this->light_pending_ = true;
    this->light_pending_on_ = on;
    this->light_pending_until_ = millis() + LIGHT_CONFIRM_WINDOW_MS;
}

void BikeEntities::publish_ble_status_(const char *status) {
    if (status == this->last_ble_status_)
        return;
    this->last_ble_status_ = status;
    ESP_LOGD(TAG, "BLE status: %s", status);
    if (this->ble_status_text_sensor_ != nullptr)
        this->ble_status_text_sensor_->publish_state(status);
}

}  // namespace esphome::tenways

#endif  // USE_ESP32
