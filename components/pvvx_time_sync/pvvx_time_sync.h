#pragma once

#include "esphome/core/defines.h"

#ifdef USE_ESP32

#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/components/esp32_ble_client/ble_client_base.h"
#include "esphome/components/time/real_time_clock.h"
#ifdef USE_UDP
#include "esphome/components/udp/udp_component.h"
#endif

#include <string>
#include <vector>

namespace esphome::pvvx_time_sync {

namespace espbt = esphome::esp32_ble_tracker;

// Peer boards share these over UDP; INELIGIBLE means "do not wait for me".
static constexpr int8_t RSSI_INELIGIBLE = -128;
static constexpr uint16_t AGE_UNKNOWN = 0xFFFF;

struct PeerObservation {
  uint32_t node_id{0};
  int8_t rssi{RSSI_INELIGIBLE};
  uint32_t received_ms{0};
};

struct Target {
  uint64_t address{0};
  std::string name;
  float rssi{-127.0f};
  bool seen{false};
  uint32_t last_seen_ms{0};
  esp_ble_addr_type_t addr_type{BLE_ADDR_TYPE_PUBLIC};
  bool synced{false};
  uint32_t last_sync_ms{0};
  bool waiting{false};
  uint32_t wait_until_ms{0};
  uint8_t failures{0};
  bool yielded{false};
  std::vector<PeerObservation> peers;
};

/// Single BLE client that visits each configured thermometer in turn: connect, write the local time to the
/// pvvx command characteristic, disconnect. Only one connection slot is used regardless of the device count.
class PvvxTimeSync : public esp32_ble_client::BLEClientBase {
 public:
  void setup() override;
  void dump_config() override;
  bool parse_device(const espbt::ESPBTDevice &device) override;
  bool gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                           esp_ble_gattc_cb_param_t *param) override;

  void set_time(time::RealTimeClock *time) { this->time_ = time; }
  void add_device(uint64_t address, const std::string &name);
  void set_sync_interval(uint32_t ms) { this->sync_interval_ms_ = ms; }
  void set_retry_interval(uint32_t ms) { this->retry_interval_ms_ = ms; }
  void set_backoff_interval(uint32_t ms) { this->backoff_interval_ms_ = ms; }
  void set_startup_delay(uint32_t ms) { this->startup_delay_ms_ = ms; }
  void set_max_failures(uint8_t count) { this->max_failures_ = count; }
  void set_min_rssi(int8_t rssi) { this->min_rssi_ = rssi; }
  void set_node_id(uint32_t id) { this->node_id_ = id; }
  void set_broadcast_interval(uint32_t ms) { this->broadcast_interval_ms_ = ms; }
#ifdef USE_UDP
  void set_udp(udp::UDPComponent *udp) { this->udp_ = udp; }
#endif

  /// Marks every device as unsynced so the next advertisement triggers a new sync.
  void sync_now();

 protected:
  Target *find_target_(uint64_t address);
  bool should_sync_(Target &target, uint32_t now);
  bool has_better_peer_(const Target &target, uint32_t now) const;
  void housekeeping_();
  void on_services_ready_();
  void write_time_();
  void finish_(bool ok);
  void mark_synced_(Target &target, uint32_t at_ms);

#ifdef USE_UDP
  void broadcast_state_();
  void on_packet_(const uint8_t *data, size_t len);
#endif

  time::RealTimeClock *time_{nullptr};
  std::vector<Target> targets_;
  Target *active_{nullptr};
  uint16_t char_handle_{0};

  uint32_t sync_interval_ms_{24 * 3600 * 1000UL};
  uint32_t retry_interval_ms_{60 * 1000UL};
  uint32_t backoff_interval_ms_{15 * 60 * 1000UL};
  uint32_t startup_delay_ms_{60 * 1000UL};
  uint32_t broadcast_interval_ms_{30 * 1000UL};
  uint32_t node_id_{0};
  uint8_t max_failures_{3};
  int8_t min_rssi_{-90};
#ifdef USE_UDP
  udp::UDPComponent *udp_{nullptr};
#endif
};

template<typename... Ts> class SyncNowAction : public Action<Ts...>, public Parented<PvvxTimeSync> {
 public:
  void play(const Ts &...x) override { this->parent_->sync_now(); }
};

}  // namespace esphome::pvvx_time_sync

#endif  // USE_ESP32
