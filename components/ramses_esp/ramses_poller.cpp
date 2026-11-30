#include "ramses_poller.h"
#include <algorithm>
#include <cstring>

namespace esphome {
namespace ramses_esp {

RamsesPoller::DesiredTaskSpec
RamsesPoller::make_simple_spec(const RamsesAddress &addr, uint16_t opcode,
                               PollerDeviceType type, uint32_t interval_s,
                               uint32_t retry_interval_s) {
  DesiredTaskSpec spec;
  spec.key = PollingTaskKey{
      .device_addr = addr,
      .opcode = opcode,
      .has_subkey = false,
      .subkey = 0,
  };
  spec.interval_s = interval_s;
  spec.retry_interval_s = retry_interval_s;
  RamsesPoller::default_rq_payload(opcode, type, spec.payload,
                                   spec.payload_len);
  return spec;
}

RamsesPoller::DesiredTaskSpec
RamsesPoller::make_subkey_spec(const RamsesAddress &addr, uint16_t opcode,
                               uint8_t subkey, uint32_t interval_s,
                               const uint8_t *payload, uint8_t payload_len) {
  DesiredTaskSpec spec;
  spec.key = PollingTaskKey{
      .device_addr = addr,
      .opcode = opcode,
      .has_subkey = true,
      .subkey = subkey,
  };
  spec.interval_s = interval_s;
  spec.retry_interval_s = 0;
  spec.payload_len = std::min<uint8_t>(payload_len, sizeof(spec.payload));
  if (payload != nullptr && spec.payload_len > 0) {
    std::memcpy(spec.payload, payload, spec.payload_len);
  }
  return spec;
}

namespace {

bool is_valid_sensor_binding_addr(const RamsesAddress &addr) {
  if (!addr.is_valid)
    return false;
  if (addr.dev_class == 0 && addr.id == 0)
    return false;
  if (addr.dev_class == 63)
    return false;
  return true;
}

} // namespace

PollerDeviceType RamsesPoller::infer_device_type(const RamsesAddress &addr) {
  switch (addr.dev_class) {
  case 1:
    return PollerDeviceType::CTL;
  case 2:
    return PollerDeviceType::UFC;
  case 10:
    return PollerDeviceType::OTB;
  case 13:
    return PollerDeviceType::BDR;
  case 18:
    return PollerDeviceType::HGI;
  case 32:
    return PollerDeviceType::FAN;
  case 3:
  case 4:
  case 7:
  case 22:
  case 29:
  case 34:
  case 37:
    return PollerDeviceType::BATTERY;
  default:
    return PollerDeviceType::DEFAULT;
  }
}

void RamsesPoller::default_rq_payload(uint16_t opcode, PollerDeviceType type,
                                      uint8_t *out, uint8_t &out_len) {
  if (out == nullptr) {
    out_len = 0;
    return;
  }
  if (opcode == 0x2E04) {
    // SystemModePayload requires FF; bare 00 is ignored by some CTLs.
    out[0] = 0xFF;
  } else if (opcode == 0x1100 && type != PollerDeviceType::BDR) {
    // Evohome CTLs require the FC domain index for 1100 TPI queries.
    out[0] = 0xFC;
  } else {
    out[0] = 0x00;
  }
  out_len = 1;
}

void RamsesPoller::set_gateway_address(const RamsesAddress &addr) {
  if (addr.is_valid) {
    this->gateway_addr_ = addr;
  }
}

void RamsesPoller::register_device(const RamsesAddress &addr,
                                   PollerDeviceType type, uint64_t now_ms,
                                   bool is_battery, bool is_faked) {
  if (!addr.is_valid || addr.dev_class == 63)
    return;

  PollerDeviceType resolved =
      (type == PollerDeviceType::AUTO) ? infer_device_type(addr) : type;

  auto [it, inserted] = this->devices_.emplace(addr, PolledDevice{});
  PolledDevice &dev = it->second;
  if (inserted) {
    dev.address = addr;
    dev.type = resolved;
    dev.is_battery = is_battery || (resolved == PollerDeviceType::BATTERY);
    dev.is_faked = is_faked;
  } else {
    if (is_battery || resolved == PollerDeviceType::BATTERY)
      dev.is_battery = true;
    if (is_faked)
      dev.is_faked = true;

    // Never downgrade FAN to CO2/DEFAULT via passive registration; use
    // reclassify_device() when reclassification is intentional.
    if (type != PollerDeviceType::AUTO) {
      bool allow_update = !(dev.type == PollerDeviceType::FAN &&
                            (resolved == PollerDeviceType::CO2 ||
                             resolved == PollerDeviceType::DEFAULT));
      if (allow_update) {
        dev.type = resolved;
      }
    }
  }

  this->refresh_device_tasks(dev, now_ms);
}

void RamsesPoller::reclassify_device(const RamsesAddress &addr,
                                     PollerDeviceType new_type,
                                     uint64_t now_ms) {
  if (!addr.is_valid || addr.dev_class == 63)
    return;

  PollerDeviceType resolved =
      (new_type == PollerDeviceType::AUTO) ? infer_device_type(addr) : new_type;

  auto [it, inserted] = this->devices_.emplace(addr, PolledDevice{});
  PolledDevice &dev = it->second;
  if (inserted) {
    dev.address = addr;
  }
  dev.type = resolved;
  dev.is_battery = (resolved == PollerDeviceType::BATTERY);
  this->refresh_device_tasks(dev, now_ms);
}

void RamsesPoller::register_zone(const RamsesAddress &ctl_addr,
                                 uint8_t zone_index, bool has_sensor,
                                 uint64_t now_ms) {
  if (!ctl_addr.is_valid || ctl_addr.dev_class == 63)
    return;

  if (this->devices_.find(ctl_addr) == this->devices_.end()) {
    PollerDeviceType type = (ctl_addr.dev_class == 1) ? PollerDeviceType::CTL
                                                      : PollerDeviceType::AUTO;
    this->register_device(ctl_addr, type, now_ms);
  }

  auto it = this->devices_.find(ctl_addr);
  if (it == this->devices_.end())
    return;

  PolledDevice &dev = it->second;
  auto [zit, zinserted] = dev.zones.emplace(
      zone_index, PolledZone{.index = zone_index, .has_sensor = has_sensor});
  if (!zinserted && has_sensor) {
    zit->second.has_sensor = true;
  }
  this->refresh_device_tasks(dev, now_ms);
}

void RamsesPoller::set_zone_has_sensor(const RamsesAddress &ctl_addr,
                                       uint8_t zone_index, bool has_sensor,
                                       uint64_t now_ms) {
  auto it = this->devices_.find(ctl_addr);
  if (it == this->devices_.end())
    return;

  PolledDevice &dev = it->second;
  auto [zit, zinserted] = dev.zones.emplace(
      zone_index, PolledZone{.index = zone_index, .has_sensor = has_sensor});
  if (!zinserted) {
    zit->second.has_sensor = has_sensor;
  }
  this->refresh_device_tasks(dev, now_ms);
}

const PolledDevice *RamsesPoller::get_device(const RamsesAddress &addr) const {
  auto it = this->devices_.find(addr);
  return (it != this->devices_.end()) ? &it->second : nullptr;
}

void RamsesPoller::on_message(const RamsesMessage &msg, uint64_t now_ms) {
  if (!(msg.fields & RAMSES_F_ADDR0))
    return;

  RamsesAddress src = RamsesAddress::from_bytes(msg.addr[0]);
  auto it = this->devices_.find(src);
  if (it == this->devices_.end())
    return;

  PolledDevice &dev = it->second;
  dev.has_been_seen = true;
  dev.last_seen_ms = now_ms;
  dev.missed_polls = 0;

  uint16_t opcode = (static_cast<uint16_t>(msg.opcode[0]) << 8) | msg.opcode[1];

  // Confirm 10D0 support on FAN RP replies and swap keep-alive roles.
  if (dev.type == PollerDeviceType::FAN && msg.type == RAMSES_MSG_RP &&
      opcode == 0x10D0 && !dev.supports_10d0) {
    dev.supports_10d0 = true;
    this->refresh_device_tasks(dev, now_ms);
  }

  // Learn authoritative role-04 (zone_sensor) bindings from CTL 000C replies
  // so redundant 30C9 and 000C polls can be pruned once bound.
  if (dev.type == PollerDeviceType::CTL && opcode == 0x000C) {
    auto dec = ZoneRolePayload::decode(msg.payload, msg.n_payload);
    if (dec.has_value()) {
      bool changed = false;
      for (const auto &item : dec->bindings) {
        if (item.role != 0x04 ||
            !is_valid_sensor_binding_addr(item.device_address))
          continue;
        auto zit = dev.zones.find(item.zone_index);
        if (zit != dev.zones.end() && !zit->second.has_sensor) {
          zit->second.has_sensor = true;
          changed = true;
        }
      }
      if (changed) {
        this->refresh_device_tasks(dev, now_ms);
      }
    }
  }
}

void RamsesPoller::collect_desired_tasks(
    const PolledDevice &dev, std::vector<DesiredTaskSpec> &out) const {
  out.clear();

  if (dev.type == PollerDeviceType::HGI ||
      dev.type == PollerDeviceType::BATTERY || dev.is_battery || dev.is_faked) {
    return;
  }

  switch (dev.type) {
  case PollerDeviceType::CTL: {
    out.push_back(
        make_simple_spec(dev.address, 0x10E0, dev.type, POLL_INTERVAL_DAILY_S));
    out.push_back(make_simple_spec(dev.address, 0x1F41, dev.type,
                                   POLL_INTERVAL_HOURLY_S));
    out.push_back(
        make_simple_spec(dev.address, 0x2E04, dev.type, POLL_INTERVAL_DAILY_S));
    out.push_back(make_simple_spec(dev.address, 0x313F, dev.type,
                                   POLL_INTERVAL_EVERY_12_HOURS_S));
    out.push_back(make_simple_spec(dev.address, 0x1100, dev.type,
                                   POLL_INTERVAL_EVERY_12_HOURS_S));

    for (const auto &[z_idx, zone] : dev.zones) {
      const uint8_t zone_zero[2]{z_idx, 0x00};
      out.push_back(make_subkey_spec(dev.address, 0x0004, z_idx,
                                     POLL_INTERVAL_EVERY_6_HOURS_S, zone_zero,
                                     2));
      out.push_back(make_subkey_spec(dev.address, 0x2349, z_idx,
                                     POLL_INTERVAL_ZONE_TEMP_S, zone_zero, 2));
      if (!zone.has_sensor) {
        out.push_back(make_subkey_spec(dev.address, 0x30C9, z_idx,
                                       POLL_INTERVAL_ZONE_TEMP_S, &z_idx, 1));
        const uint8_t role_sensor[2]{z_idx, 0x04};
        out.push_back(make_subkey_spec(dev.address, 0x000C, z_idx,
                                       POLL_INTERVAL_EVERY_6_HOURS_S,
                                       role_sensor, 2));
      }
    }
    break;
  }

  case PollerDeviceType::OTB: {
    out.push_back(
        make_simple_spec(dev.address, 0x10E0, dev.type, POLL_INTERVAL_DAILY_S));
    out.push_back(make_simple_spec(dev.address, 0x3EF0, dev.type,
                                   POLL_INTERVAL_HOURLY_S));
    for (uint8_t data_id : OpenThermPayload::POLL_DATA_IDS) {
      auto encoded = OpenThermPayload::encode_query_payload(data_id);
      if (encoded.has_value()) {
        out.push_back(make_subkey_spec(dev.address, 0x3220, data_id,
                                       POLL_INTERVAL_HOURLY_S, encoded->data(),
                                       static_cast<uint8_t>(encoded->size())));
      }
    }
    break;
  }

  case PollerDeviceType::UFC: {
    out.push_back(
        make_simple_spec(dev.address, 0x10E0, dev.type, POLL_INTERVAL_DAILY_S));
    out.push_back(make_simple_spec(dev.address, 0x1F09, dev.type,
                                   POLL_INTERVAL_HOURLY_S));
    break;
  }

  case PollerDeviceType::FAN: {
    if (!dev.supports_10d0) {
      out.push_back(make_simple_spec(dev.address, 0x10E0, dev.type,
                                     POLL_INTERVAL_FAN_KEEP_ALIVE_S,
                                     POLL_INTERVAL_FAN_KEEP_ALIVE_RETRY_S));
      out.push_back(make_simple_spec(dev.address, 0x10D0, dev.type,
                                     POLL_INTERVAL_DAILY_S, 0));
    } else {
      out.push_back(make_simple_spec(dev.address, 0x10E0, dev.type,
                                     POLL_INTERVAL_DAILY_S, 0));
      out.push_back(make_simple_spec(dev.address, 0x10D0, dev.type,
                                     POLL_INTERVAL_FAN_KEEP_ALIVE_S,
                                     POLL_INTERVAL_FAN_KEEP_ALIVE_RETRY_S));
    }
    break;
  }

  case PollerDeviceType::BDR:
  case PollerDeviceType::CO2:
  case PollerDeviceType::DEFAULT:
  default:
    out.push_back(
        make_simple_spec(dev.address, 0x10E0, dev.type, POLL_INTERVAL_DAILY_S));
    break;
  }
}

void RamsesPoller::refresh_device_tasks(const PolledDevice &dev,
                                        uint64_t now_ms) {
  std::vector<DesiredTaskSpec> desired;
  this->collect_desired_tasks(dev, desired);

  // Prune any existing tasks for this device that are no longer desired.
  for (auto it = this->tasks_.begin(); it != this->tasks_.end();) {
    if (it->first.device_addr == dev.address) {
      bool keep = std::any_of(
          desired.begin(), desired.end(),
          [&](const DesiredTaskSpec &spec) { return spec.key == it->first; });
      if (!keep) {
        it = this->tasks_.erase(it);
        continue;
      }
    }
    ++it;
  }

  for (const DesiredTaskSpec &spec : desired) {
    auto it = this->tasks_.find(spec.key);
    if (it == this->tasks_.end()) {
      uint32_t delay_s =
          (spec.key.opcode == 0x2E04)
              ? POLL_STARTUP_DELAY_2E04_S
              : std::min(spec.interval_s, POLL_STARTUP_DELAY_DEFAULT_S);
      PollingTask task;
      task.key = spec.key;
      task.interval_s = spec.interval_s;
      task.retry_interval_s = spec.retry_interval_s;
      task.startup_delay_s = delay_s;
      task.next_due_ms = now_ms + static_cast<uint64_t>(delay_s) * 1000ULL;
      task.payload_len = spec.payload_len;
      std::memcpy(task.payload, spec.payload, spec.payload_len);
      this->tasks_.emplace(spec.key, task);
    } else {
      PollingTask &task = it->second;
      task.retry_interval_s = spec.retry_interval_s;
      task.payload_len = spec.payload_len;
      std::memset(task.payload, 0, sizeof(task.payload));
      std::memcpy(task.payload, spec.payload, spec.payload_len);
      if (task.interval_s != spec.interval_s) {
        task.interval_s = spec.interval_s;
        task.next_due_ms =
            now_ms + static_cast<uint64_t>(spec.interval_s) * 1000ULL;
      }
    }
  }
}

void RamsesPoller::update_missed_polls(uint64_t now_ms) {
  const uint64_t timeout_ms =
      static_cast<uint64_t>(POLL_REPLY_TIMEOUT_S) * 1000ULL;
  for (auto &[key, task] : this->tasks_) {
    if (!task.has_been_polled)
      continue;
    if (task.has_missed_at && task.last_missed_at_ms == task.last_polled_ms)
      continue;
    if (now_ms < task.last_polled_ms ||
        now_ms - task.last_polled_ms < timeout_ms)
      continue;

    task.has_missed_at = true;
    task.last_missed_at_ms = task.last_polled_ms;

    auto dev_it = this->devices_.find(key.device_addr);
    if (dev_it == this->devices_.end())
      continue;
    PolledDevice &dev = dev_it->second;
    if (!dev.has_been_seen || dev.last_seen_ms <= task.last_polled_ms) {
      task.failures++;
      dev.missed_polls++;
    }
  }
}

void RamsesPoller::update_fan_retries(uint64_t now_ms) {
  const uint64_t fan_hb_ms =
      static_cast<uint64_t>(POLL_HEARTBEAT_TIMEOUT_FAN_S) * 1000ULL;

  for (auto &[key, task] : this->tasks_) {
    if (task.retry_interval_s == 0 || !task.has_been_polled)
      continue;

    auto dev_it = this->devices_.find(key.device_addr);
    if (dev_it == this->devices_.end())
      continue;
    const PolledDevice &dev = dev_it->second;
    if (!dev.has_been_seen)
      continue;

    if (dev.last_seen_ms > task.last_polled_ms) {
      uint64_t regular_due = task.last_polled_ms +
                             static_cast<uint64_t>(task.interval_s) * 1000ULL;
      if (task.next_due_ms < regular_due) {
        task.next_due_ms = regular_due;
      }
    } else if (now_ms >= dev.last_seen_ms &&
               now_ms - dev.last_seen_ms < fan_hb_ms) {
      uint64_t retry_due =
          task.last_polled_ms +
          static_cast<uint64_t>(task.retry_interval_s) * 1000ULL;
      if (task.next_due_ms > retry_due) {
        task.next_due_ms = retry_due;
      }
    }
  }
}

RamsesMessage RamsesPoller::build_poll_message(const PollingTask &task) const {
  RamsesMessageBuilder builder = RamsesMessageBuilder::query();
  if (task.key.device_addr == this->gateway_addr_) {
    builder.addr0(this->gateway_addr_).addr2(task.key.device_addr);
  } else {
    builder.from(this->gateway_addr_).to(task.key.device_addr);
  }
  return builder.opcode(task.key.opcode)
      .payload(task.payload, task.payload_len)
      .build();
}

size_t RamsesPoller::tick(uint64_t now_ms, const SendCallback &send_fn) {
  if (!this->enabled_ || this->tcp_client_connected_)
    return 0;

  if (!this->shadow_mode_) {
    this->update_missed_polls(now_ms);
    this->update_fan_retries(now_ms);

    if (this->has_sent_any_ && now_ms >= this->last_tx_ms_ &&
        (now_ms - this->last_tx_ms_ < POLL_INTER_CMD_GAP_MS)) {
      return 0;
    }
  }

  PollingTask *best_task = nullptr;
  for (auto &[key, task] : this->tasks_) {
    if (task.next_due_ms <= now_ms) {
      if (best_task == nullptr || task.next_due_ms < best_task->next_due_ms) {
        best_task = &task;
      }
    }
  }

  if (best_task == nullptr)
    return 0;

  if (!this->shadow_mode_) {
    RamsesMessage msg = this->build_poll_message(*best_task);
    bool ok = send_fn ? send_fn(msg) : false;
    if (!ok)
      return 0;
    this->last_tx_ms_ = now_ms;
    this->has_sent_any_ = true;
  }

  best_task->has_been_polled = true;
  best_task->last_polled_ms = now_ms;
  best_task->next_due_ms =
      now_ms + static_cast<uint64_t>(best_task->interval_s) * 1000ULL;
  return 1;
}

} // namespace ramses_esp
} // namespace esphome
