#include "pvvx_time_sync.h"

#ifdef USE_ESP32

#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace esphome::pvvx_time_sync {

static const char *const TAG = "pvvx_time_sync";

static constexpr uint16_t PVVX_SERVICE_UUID = 0x1F10;
static constexpr uint16_t PVVX_COMMAND_CHAR_UUID = 0x1F1F;
static constexpr uint8_t PVVX_CMD_SET_TIME = 0x23;

static constexpr uint32_t ATTEMPT_TIMEOUT_MS = 30000;
static constexpr uint32_t WRITE_SETTLE_MS = 500;
static constexpr uint32_t HOUSEKEEPING_INTERVAL_MS = 10000;
static constexpr uint32_t RSSI_TTL_MS = 120000;

#ifdef USE_UDP
static constexpr uint8_t PACKET_MAGIC[4] = {'P', 'V', 'T', 'S'};
static constexpr uint8_t PACKET_VERSION = 1;
static constexpr size_t PACKET_HEADER_SIZE = 10;
static constexpr size_t PACKET_ENTRY_SIZE = 9;
#endif

static void format_address(uint64_t address, char *buf) {
  snprintf(buf, 18, "%02X:%02X:%02X:%02X:%02X:%02X", (unsigned) ((address >> 40) & 0xFF),
           (unsigned) ((address >> 32) & 0xFF), (unsigned) ((address >> 24) & 0xFF),
           (unsigned) ((address >> 16) & 0xFF), (unsigned) ((address >> 8) & 0xFF), (unsigned) (address & 0xFF));
}

static const char *target_label(const Target &target, char *buf) {
  if (!target.name.empty())
    return target.name.c_str();
  format_address(target.address, buf);
  return buf;
}

static int8_t rounded_rssi(float rssi) {
  return (int8_t) std::max(-127.0f, std::min(0.0f, std::roundf(rssi)));
}

void PvvxTimeSync::setup() {
  BLEClientBase::setup();
  this->set_interval("housekeeping", HOUSEKEEPING_INTERVAL_MS, [this]() { this->housekeeping_(); });
#ifdef USE_UDP
  if (this->udp_ != nullptr) {
    this->udp_->add_listener([this](std::span<const uint8_t> data) { this->on_packet_(data.data(), data.size()); });
    this->set_interval("broadcast", this->broadcast_interval_ms_, [this]() { this->broadcast_state_(); });
  }
#endif
}

void PvvxTimeSync::dump_config() {
  ESP_LOGCONFIG(TAG,
                "PVVX Time Sync:\n"
                "  Devices: %u\n"
                "  Sync interval: %" PRIu32 "s\n"
                "  Retry interval: %" PRIu32 "s\n"
                "  Backoff interval: %" PRIu32 "s\n"
                "  Min RSSI: %d dBm\n"
                "  Max consecutive failures: %u\n"
                "  Node ID: %08" PRIX32,
                (unsigned) this->targets_.size(), this->sync_interval_ms_ / 1000, this->retry_interval_ms_ / 1000,
                this->backoff_interval_ms_ / 1000, this->min_rssi_, this->max_failures_, this->node_id_);
#ifdef USE_UDP
  ESP_LOGCONFIG(TAG, "  Peer coordination: %s", YESNO(this->udp_ != nullptr));
#endif
  for (const auto &target : this->targets_) {
    char buf[18];
    format_address(target.address, buf);
    ESP_LOGCONFIG(TAG, "  - %s%s%s", buf, target.name.empty() ? "" : " ", target.name.c_str());
  }
}

void PvvxTimeSync::add_device(uint64_t address, const std::string &name) {
  Target target;
  target.address = address;
  target.name = name;
  this->targets_.push_back(std::move(target));
}

void PvvxTimeSync::sync_now() {
  for (auto &target : this->targets_) {
    target.synced = false;
    target.waiting = false;
    target.yielded = false;
    target.failures = 0;
  }
}

Target *PvvxTimeSync::find_target_(uint64_t address) {
  for (auto &target : this->targets_) {
    if (target.address == address)
      return &target;
  }
  return nullptr;
}

bool PvvxTimeSync::has_better_peer_(const Target &target, uint32_t now) const {
  const int8_t mine = rounded_rssi(target.rssi);
  const uint32_t peer_ttl = this->broadcast_interval_ms_ * 3;
  for (const auto &peer : target.peers) {
    if (now - peer.received_ms > peer_ttl || peer.rssi == RSSI_INELIGIBLE)
      continue;
    if (peer.rssi > mine || (peer.rssi == mine && peer.node_id < this->node_id_))
      return true;
  }
  return false;
}

bool PvvxTimeSync::should_sync_(Target &target, uint32_t now) {
  if (now < this->startup_delay_ms_)
    return false;
  if (target.synced)
    return false;
  if (target.waiting) {
    if ((int32_t) (now - target.wait_until_ms) < 0)
      return false;
    target.waiting = false;
    target.yielded = false;
  }
  if (target.rssi < this->min_rssi_)
    return false;
  if (this->time_ == nullptr || !this->time_->now().is_valid())
    return false;
  return !this->has_better_peer_(target, now);
}

bool PvvxTimeSync::parse_device(const espbt::ESPBTDevice &device) {
  Target *target = this->find_target_(device.address_uint64());
  if (target == nullptr)
    return false;

  const uint32_t now = millis();
  const float rssi = (float) device.get_rssi();
  if (target->seen && now - target->last_seen_ms < RSSI_TTL_MS) {
    target->rssi = 0.8f * target->rssi + 0.2f * rssi;
  } else {
    target->rssi = rssi;
  }
  target->seen = true;
  target->last_seen_ms = now;
  target->addr_type = device.get_address_type();

  if (this->active_ != nullptr || this->state() != espbt::ClientState::IDLE || this->gattc_if_ == ESP_GATT_IF_NONE)
    return false;
  if (!this->should_sync_(*target, now))
    return false;

  char buf[18];
  ESP_LOGD(TAG, "[%s] Starting sync (RSSI %d dBm)", target_label(*target, buf), rounded_rssi(target->rssi));
  this->active_ = target;
  this->set_address(target->address);
  this->set_remote_addr_type(target->addr_type);
  this->set_state(espbt::ClientState::DISCOVERED);
  this->set_timeout("attempt", ATTEMPT_TIMEOUT_MS, [this]() { this->finish_(false); });
  return true;
}

bool PvvxTimeSync::gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                                       esp_ble_gattc_cb_param_t *param) {
  if (!BLEClientBase::gattc_event_handler(event, gattc_if, param))
    return false;
  if (this->active_ == nullptr)
    return true;

  switch (event) {
    case ESP_GATTC_OPEN_EVT:
      if (param->open.status != ESP_GATT_OK && param->open.status != ESP_GATT_ALREADY_OPEN)
        this->finish_(false);
      break;
    case ESP_GATTC_SEARCH_CMPL_EVT:
      this->on_services_ready_();
      break;
    case ESP_GATTC_WRITE_CHAR_EVT:
      if (param->write.status != ESP_GATT_OK) {
        ESP_LOGW(TAG, "Write failed, status=%d", param->write.status);
        this->finish_(false);
      }
      break;
    case ESP_GATTC_DISCONNECT_EVT:
    case ESP_GATTC_CLOSE_EVT:
      this->finish_(false);
      break;
    default:
      break;
  }
  return true;
}

void PvvxTimeSync::on_services_ready_() {
  auto *chr = this->get_characteristic(PVVX_SERVICE_UUID, PVVX_COMMAND_CHAR_UUID);
  if (chr == nullptr) {
    char buf[18];
    ESP_LOGW(TAG, "[%s] Command characteristic 0x%04X/0x%04X not found; is this a pvvx firmware?",
             target_label(*this->active_, buf), PVVX_SERVICE_UUID, PVVX_COMMAND_CHAR_UUID);
    this->finish_(false);
    return;
  }
  this->char_handle_ = chr->handle;
  this->write_time_();
}

void PvvxTimeSync::write_time_() {
  auto now = this->time_->now();
  if (!now.is_valid()) {
    this->finish_(false);
    return;
  }
  // The thermometer displays whatever it is given, so send the local wall-clock time as a timestamp.
  now.recalc_timestamp_utc(true);
  const uint32_t ts = (uint32_t) now.timestamp;
  const uint8_t blk[5] = {PVVX_CMD_SET_TIME, (uint8_t) ts, (uint8_t) (ts >> 8), (uint8_t) (ts >> 16),
                          (uint8_t) (ts >> 24)};
  auto status = esp_ble_gattc_write_char(this->get_gattc_if(), this->get_conn_id(), this->char_handle_, sizeof(blk),
                                         const_cast<uint8_t *>(blk), ESP_GATT_WRITE_TYPE_NO_RSP, ESP_GATT_AUTH_REQ_NONE);
  if (status != ESP_OK) {
    ESP_LOGW(TAG, "esp_ble_gattc_write_char failed, status=%d", status);
    this->finish_(false);
    return;
  }
  this->set_timeout("finish", WRITE_SETTLE_MS, [this]() { this->finish_(true); });
}

void PvvxTimeSync::mark_synced_(Target &target, uint32_t at_ms) {
  target.synced = true;
  target.last_sync_ms = at_ms;
  target.failures = 0;
  target.waiting = false;
  target.yielded = false;
}

void PvvxTimeSync::finish_(bool ok) {
  Target *target = this->active_;
  if (target == nullptr)
    return;
  this->active_ = nullptr;
  this->char_handle_ = 0;
  this->cancel_timeout("attempt");
  this->cancel_timeout("finish");

  const uint32_t now = millis();
  char buf[18];
  if (ok) {
    this->mark_synced_(*target, now);
    ESP_LOGI(TAG, "[%s] Time synced (RSSI %d dBm)", target_label(*target, buf), rounded_rssi(target->rssi));
  } else {
    target->failures++;
    target->waiting = true;
    if (target->failures >= this->max_failures_) {
      target->failures = 0;
      target->yielded = true;
      target->wait_until_ms = now + this->backoff_interval_ms_;
      ESP_LOGW(TAG, "[%s] Sync failed %u times, yielding for %" PRIu32 "s", target_label(*target, buf),
               this->max_failures_, this->backoff_interval_ms_ / 1000);
    } else {
      target->wait_until_ms = now + this->retry_interval_ms_ + random_uint32() % (this->retry_interval_ms_ / 2 + 1);
      ESP_LOGW(TAG, "[%s] Sync attempt failed, retrying later", target_label(*target, buf));
    }
  }

  switch (this->state()) {
    case espbt::ClientState::DISCOVERED:
      this->set_state(espbt::ClientState::IDLE);
      break;
    case espbt::ClientState::IDLE:
    case espbt::ClientState::DISCONNECTING:
      break;
    default:
      this->disconnect();
      break;
  }
#ifdef USE_UDP
  if (ok || target->yielded)
    this->broadcast_state_();
#endif
}

void PvvxTimeSync::housekeeping_() {
  const uint32_t now = millis();
  for (auto &target : this->targets_) {
    if (target.synced && now - target.last_sync_ms >= this->sync_interval_ms_)
      target.synced = false;
  }
}

#ifdef USE_UDP
void PvvxTimeSync::broadcast_state_() {
  if (this->udp_ == nullptr)
    return;
  const uint32_t now = millis();
  std::vector<uint8_t> buf(PACKET_HEADER_SIZE);
  memcpy(buf.data(), PACKET_MAGIC, sizeof(PACKET_MAGIC));
  buf[4] = PACKET_VERSION;
  for (int i = 0; i < 4; i++)
    buf[5 + i] = (uint8_t) (this->node_id_ >> (8 * i));

  uint8_t count = 0;
  for (const auto &target : this->targets_) {
    const bool fresh = target.seen && now - target.last_seen_ms <= RSSI_TTL_MS;
    if (!fresh && !target.synced)
      continue;
    const int8_t rssi = (fresh && !target.yielded) ? rounded_rssi(target.rssi) : RSSI_INELIGIBLE;
    uint16_t age = AGE_UNKNOWN;
    if (target.synced)
      age = (uint16_t) std::min<uint32_t>((now - target.last_sync_ms) / 60000UL, AGE_UNKNOWN - 1);
    for (int i = 0; i < 6; i++)
      buf.push_back((uint8_t) (target.address >> (8 * (5 - i))));
    buf.push_back((uint8_t) rssi);
    buf.push_back((uint8_t) age);
    buf.push_back((uint8_t) (age >> 8));
    count++;
  }
  if (count == 0)
    return;
  buf[9] = count;
  this->udp_->send_packet(buf);
}

void PvvxTimeSync::on_packet_(const uint8_t *data, size_t len) {
  if (len < PACKET_HEADER_SIZE || memcmp(data, PACKET_MAGIC, sizeof(PACKET_MAGIC)) != 0 ||
      data[4] != PACKET_VERSION)
    return;
  uint32_t node_id = 0;
  for (int i = 0; i < 4; i++)
    node_id |= (uint32_t) data[5 + i] << (8 * i);
  if (node_id == this->node_id_)
    return;
  const size_t count = data[9];
  if (len < PACKET_HEADER_SIZE + count * PACKET_ENTRY_SIZE)
    return;

  const uint32_t now = millis();
  for (size_t i = 0; i < count; i++) {
    const uint8_t *entry = data + PACKET_HEADER_SIZE + i * PACKET_ENTRY_SIZE;
    uint64_t address = 0;
    for (int b = 0; b < 6; b++)
      address = (address << 8) | entry[b];
    Target *target = this->find_target_(address);
    if (target == nullptr)
      continue;

    const int8_t rssi = (int8_t) entry[6];
    const uint16_t age_min = (uint16_t) (entry[7] | (entry[8] << 8));

    PeerObservation *peer = nullptr;
    for (auto &candidate : target->peers) {
      if (candidate.node_id == node_id) {
        peer = &candidate;
        break;
      }
    }
    if (peer == nullptr) {
      target->peers.emplace_back();
      peer = &target->peers.back();
      peer->node_id = node_id;
    }
    peer->rssi = rssi;
    peer->received_ms = now;

    if (age_min != AGE_UNKNOWN) {
      const uint32_t age_ms = (uint32_t) age_min * 60000UL;
      if (!target->synced || now - target->last_sync_ms > age_ms)
        this->mark_synced_(*target, now - age_ms);
    }
  }
}
#endif

}  // namespace esphome::pvvx_time_sync

#endif  // USE_ESP32
