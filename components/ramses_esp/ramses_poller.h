#pragma once

#include "ramses_decoder.h"
#include "ramses_message.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

namespace esphome {
namespace ramses_esp {

// Polling cadence & timeout constants aligned with upstream
// ramses_rf/src/ramses_rf/pipeline/polling.py
static constexpr uint32_t POLL_INTERVAL_ZONE_TEMP_S = 900;
static constexpr uint32_t POLL_INTERVAL_FAN_KEEP_ALIVE_S = 600;
static constexpr uint32_t POLL_INTERVAL_FAN_KEEP_ALIVE_RETRY_S = 120;
static constexpr uint32_t POLL_INTERVAL_HOURLY_S = 3600;
static constexpr uint32_t POLL_INTERVAL_EVERY_6_HOURS_S = 21600;
static constexpr uint32_t POLL_INTERVAL_EVERY_12_HOURS_S = 43200;
static constexpr uint32_t POLL_INTERVAL_DAILY_S = 86400;

static constexpr uint32_t POLL_STARTUP_DELAY_2E04_S = 60;
static constexpr uint32_t POLL_STARTUP_DELAY_DEFAULT_S = 120;
static constexpr uint32_t POLL_INTER_CMD_GAP_MS = 500;
static constexpr uint32_t POLL_REPLY_TIMEOUT_S = 300;
static constexpr uint32_t POLL_HEARTBEAT_TIMEOUT_FAN_S = 900;

// Canonical HGI80 source address (18:000730) matching
// ramses_tx.address.HGI_DEV_ADDR
static constexpr RamsesAddress DEFAULT_GATEWAY_ADDRESS{
    .dev_class = 18, .id = 730, .is_valid = true};

enum class PollerDeviceType : uint8_t {
  AUTO = 0,
  CTL,
  BDR,
  OTB,
  UFC,
  FAN,
  CO2,
  BATTERY,
  HGI,
  DEFAULT
};

struct PolledZone {
  uint8_t index{0};
  bool has_sensor{false};
};

struct PolledDevice {
  RamsesAddress address;
  PollerDeviceType type{PollerDeviceType::DEFAULT};
  bool is_battery{false};
  bool is_faked{false};
  bool supports_10d0{false};
  bool has_been_seen{false};
  uint64_t last_seen_ms{0};
  uint32_t missed_polls{0};
  std::map<uint8_t, PolledZone> zones;
};

struct PollingTaskKey {
  RamsesAddress device_addr;
  uint16_t opcode{0};
  bool has_subkey{false};
  uint8_t subkey{0};

  bool operator==(const PollingTaskKey &other) const {
    return device_addr == other.device_addr && opcode == other.opcode &&
           has_subkey == other.has_subkey && subkey == other.subkey;
  }

  bool operator<(const PollingTaskKey &other) const {
    if (device_addr != other.device_addr)
      return device_addr < other.device_addr;
    if (opcode != other.opcode)
      return opcode < other.opcode;
    if (has_subkey != other.has_subkey)
      return has_subkey < other.has_subkey;
    return subkey < other.subkey;
  }
};

struct PollingTask {
  PollingTaskKey key;
  uint32_t interval_s{0};
  uint32_t retry_interval_s{0};
  uint32_t startup_delay_s{0};
  uint64_t next_due_ms{0};
  bool has_been_polled{false};
  uint64_t last_polled_ms{0};
  bool has_missed_at{false};
  uint64_t last_missed_at_ms{0};
  uint32_t failures{0};
  uint8_t payload[8]{0};
  uint8_t payload_len{0};
};

/// Platform-agnostic active polling scheduler mirroring ramses_rf
/// PollingManager.
class RamsesPoller {
public:
  using SendCallback = std::function<bool(const RamsesMessage &)>;

  void set_enabled(bool enabled) { this->enabled_ = enabled; }
  bool is_enabled() const { return this->enabled_; }

  void set_tcp_client_connected(bool connected) {
    this->tcp_client_connected_ = connected;
  }
  bool is_tcp_client_connected() const { return this->tcp_client_connected_; }
  bool is_active() const {
    return this->enabled_ && !this->tcp_client_connected_;
  }

  void set_shadow_mode(bool shadow) { this->shadow_mode_ = shadow; }
  bool is_shadow_mode() const { return this->shadow_mode_; }

  void set_gateway_address(const RamsesAddress &addr);
  const RamsesAddress &get_gateway_address() const {
    return this->gateway_addr_;
  }

  /// Register a device for active polling and materialize its schedule tasks.
  void register_device(const RamsesAddress &addr,
                       PollerDeviceType type = PollerDeviceType::AUTO,
                       uint64_t now_ms = 0, bool is_battery = false,
                       bool is_faked = false);

  /// Explicitly reclassify a registered device and refresh/prune its tasks.
  void reclassify_device(const RamsesAddress &addr, PollerDeviceType new_type,
                         uint64_t now_ms = 0);

  /// Register a CTL zone for per-zone polling (0004, 2349, and sensorless
  /// 30C9/000C).
  void register_zone(const RamsesAddress &ctl_addr, uint8_t zone_index,
                     bool has_sensor = false, uint64_t now_ms = 0);

  /// Update whether a CTL zone has a dedicated sensor; prunes 30C9/000C when
  /// true.
  void set_zone_has_sensor(const RamsesAddress &ctl_addr, uint8_t zone_index,
                           bool has_sensor, uint64_t now_ms = 0);

  /// Process an inbound RF message to stamp liveness and react to 10D0 / 000C.
  void on_message(const RamsesMessage &msg, uint64_t now_ms);

  /// Advance missed-poll accounting, FAN retries, and dispatch at most one due
  /// poll.
  size_t tick(uint64_t now_ms, const SendCallback &send_fn);

  /// Construct the outbound RQ RamsesMessage corresponding to a polling task.
  RamsesMessage build_poll_message(const PollingTask &task) const;

  const std::map<PollingTaskKey, PollingTask> &get_tasks() const {
    return this->tasks_;
  }
  const PolledDevice *get_device(const RamsesAddress &addr) const;

  static PollerDeviceType infer_device_type(const RamsesAddress &addr);
  static void default_rq_payload(uint16_t opcode, PollerDeviceType type,
                                 uint8_t *out, uint8_t &out_len);

protected:
  struct DesiredTaskSpec {
    PollingTaskKey key;
    uint32_t interval_s{0};
    uint32_t retry_interval_s{0};
    uint8_t payload[8]{0};
    uint8_t payload_len{0};
  };

  void refresh_device_tasks(const PolledDevice &dev, uint64_t now_ms);
  void collect_desired_tasks(const PolledDevice &dev,
                             std::vector<DesiredTaskSpec> &out) const;
  void update_missed_polls(uint64_t now_ms);
  void update_fan_retries(uint64_t now_ms);

  static DesiredTaskSpec make_simple_spec(const RamsesAddress &addr,
                                          uint16_t opcode,
                                          PollerDeviceType type,
                                          uint32_t interval_s,
                                          uint32_t retry_interval_s = 0);
  static DesiredTaskSpec make_subkey_spec(const RamsesAddress &addr,
                                          uint16_t opcode, uint8_t subkey,
                                          uint32_t interval_s,
                                          const uint8_t *payload,
                                          uint8_t payload_len);

  bool enabled_{false};
  bool tcp_client_connected_{false};
  bool shadow_mode_{false};
  RamsesAddress gateway_addr_{DEFAULT_GATEWAY_ADDRESS};
  bool has_sent_any_{false};
  uint64_t last_tx_ms_{0};

  std::map<RamsesAddress, PolledDevice> devices_;
  std::map<PollingTaskKey, PollingTask> tasks_;
};

} // namespace ramses_esp
} // namespace esphome
