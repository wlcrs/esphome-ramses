#include "components/ramses_esp/ramses_decoder.h"
#include "components/ramses_esp/ramses_poller.h"
#include "mock/mock_ramses_esp.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace esphome::ramses_esp;

static int tests_run = 0;
static int tests_passed = 0;

#define TEST_ASSERT(cond, msg)                                                 \
  do {                                                                         \
    tests_run++;                                                               \
    if (cond) {                                                                \
      tests_passed++;                                                          \
      std::cout << "  [PASS] " << msg << "\n";                                 \
    } else {                                                                   \
      std::cerr << "  [FAIL] " << msg << " (Line " << __LINE__ << ")\n";       \
      assert(false);                                                           \
    }                                                                          \
  } while (false)

static RamsesMessage parse_msg(const std::string &hgi80) {
  RamsesMessage msg;
  bool ok = msg.from_hgi80(hgi80);
  assert(ok);
  return msg;
}

static std::string to_hex(const uint8_t *buf, size_t len) {
  std::string out;
  char tmp[4];
  for (size_t i = 0; i < len; ++i) {
    snprintf(tmp, sizeof(tmp), "%02X", buf[i]);
    out += tmp;
  }
  return out;
}

static std::string code_hex(uint16_t opcode) {
  char buf[8];
  snprintf(buf, sizeof(buf), "%04X", opcode);
  return std::string(buf);
}

static const PollingTask *find_task(const RamsesPoller &poller,
                                    const RamsesAddress &addr, uint16_t opcode,
                                    bool has_subkey = false,
                                    uint8_t subkey = 0) {
  PollingTaskKey key{addr, opcode, has_subkey, subkey};
  auto it = poller.get_tasks().find(key);
  return (it != poller.get_tasks().end()) ? &it->second : nullptr;
}

void test_ctl_schedules_and_zone_pruning() {
  std::cout << "\n--- Testing CTL Schedules, Payloads & 000C Pruning ---\n";
  RamsesPoller poller;
  RamsesAddress ctl = RamsesAddress::from_string("01:145038");

  poller.register_device(ctl, PollerDeviceType::CTL, 1000);
  poller.register_zone(ctl, 0, false, 1000);
  poller.register_zone(ctl, 1, true, 1000);

  // Device-level tasks: 10E0, 1F41, 2E04, 313F, 1100
  const auto *t_10e0 = find_task(poller, ctl, 0x10E0);
  const auto *t_1f41 = find_task(poller, ctl, 0x1F41);
  const auto *t_2e04 = find_task(poller, ctl, 0x2E04);
  const auto *t_313f = find_task(poller, ctl, 0x313F);
  const auto *t_1100 = find_task(poller, ctl, 0x1100);
  TEST_ASSERT(t_10e0 && t_10e0->interval_s == 86400 &&
                  t_10e0->startup_delay_s == 120,
              "CTL 10E0 daily with 120s startup delay");
  TEST_ASSERT(t_1f41 && t_1f41->interval_s == 3600, "CTL 1F41 hourly");
  TEST_ASSERT(t_2e04 && t_2e04->interval_s == 86400 &&
                  t_2e04->startup_delay_s == 60 &&
                  to_hex(t_2e04->payload, t_2e04->payload_len) == "FF",
              "CTL 2E04 daily with 60s early startup and FF payload");
  TEST_ASSERT(t_313f && t_313f->interval_s == 43200, "CTL 313F 12h");
  TEST_ASSERT(t_1100 && t_1100->interval_s == 43200 &&
                  to_hex(t_1100->payload, t_1100->payload_len) == "FC",
              "CTL 1100 12h with FC payload");

  // Zone 0 (sensorless): 0004, 2349, 30C9, 000C
  const auto *z0_0004 = find_task(poller, ctl, 0x0004, true, 0);
  const auto *z0_2349 = find_task(poller, ctl, 0x2349, true, 0);
  const auto *z0_30c9 = find_task(poller, ctl, 0x30C9, true, 0);
  const auto *z0_000c = find_task(poller, ctl, 0x000C, true, 0);
  TEST_ASSERT(z0_0004 && z0_0004->interval_s == 21600 &&
                  to_hex(z0_0004->payload, z0_0004->payload_len) == "0000",
              "CTL zone 0 0004 6h with payload 0000");
  TEST_ASSERT(z0_2349 && z0_2349->interval_s == 900 &&
                  to_hex(z0_2349->payload, z0_2349->payload_len) == "0000",
              "CTL zone 0 2349 15m with payload 0000");
  TEST_ASSERT(z0_30c9 && z0_30c9->interval_s == 900 &&
                  to_hex(z0_30c9->payload, z0_30c9->payload_len) == "00",
              "CTL sensorless zone 0 30C9 15m with payload 00");
  TEST_ASSERT(z0_000c && z0_000c->interval_s == 21600 &&
                  to_hex(z0_000c->payload, z0_000c->payload_len) == "0004",
              "CTL sensorless zone 0 000C 6h with payload 0004");

  // Zone 1 (has sensor): 0004 and 2349 present, 30C9 and 000C absent
  TEST_ASSERT(find_task(poller, ctl, 0x0004, true, 1) != nullptr,
              "CTL sensor zone 1 has 0004");
  TEST_ASSERT(find_task(poller, ctl, 0x2349, true, 1) != nullptr,
              "CTL sensor zone 1 has 2349");
  TEST_ASSERT(find_task(poller, ctl, 0x30C9, true, 1) == nullptr,
              "CTL sensor zone 1 skips 30C9");
  TEST_ASSERT(find_task(poller, ctl, 0x000C, true, 1) == nullptr,
              "CTL sensor zone 1 skips 000C");

  // Incoming 000C RP with role 04 (zone_sensor) prunes zone 0's 30C9 and 000C
  poller.on_message(
      parse_msg("045 RP --- 01:145038 18:000730 --:------ 000C 005 00040D11E2"),
      5000);
  TEST_ASSERT(find_task(poller, ctl, 0x30C9, true, 0) == nullptr &&
                  find_task(poller, ctl, 0x000C, true, 0) == nullptr,
              "CTL 000C role-04 reply prunes 30C9 and 000C for zone 0");
  TEST_ASSERT(find_task(poller, ctl, 0x2349, true, 0) != nullptr,
              "CTL 000C role-04 reply keeps 2349 for zone 0");
}

void test_otb_ufc_bdr_co2_and_battery_exclusions() {
  std::cout << "\n--- Testing OTB, UFC, BDR, CO2 & Battery Exclusions ---\n";
  RamsesPoller poller;

  RamsesAddress otb = RamsesAddress::from_string("10:048122");
  RamsesAddress ufc = RamsesAddress::from_string("02:088037");
  RamsesAddress bdr = RamsesAddress::from_string("13:123456");
  RamsesAddress co2 = RamsesAddress::from_string("32:090174");
  RamsesAddress hgi = RamsesAddress::from_string("18:000730");

  poller.register_device(otb, PollerDeviceType::OTB, 0);
  poller.register_device(ufc, PollerDeviceType::UFC, 0);
  poller.register_device(bdr, PollerDeviceType::BDR, 0);
  poller.register_device(co2, PollerDeviceType::CO2, 0);
  poller.register_device(hgi, PollerDeviceType::HGI, 0);

  // Battery & faked devices must generate 0 tasks
  const char *battery_addrs[] = {"03:111111", "04:089123", "07:012345",
                                 "22:012345", "29:012345", "34:012345",
                                 "37:140340"};
  for (const char *addr_s : battery_addrs) {
    RamsesAddress ba = RamsesAddress::from_string(addr_s);
    poller.register_device(ba, PollerDeviceType::AUTO, 0);
    bool any_task = false;
    for (const auto &[k, t] : poller.get_tasks()) {
      if (k.device_addr == ba)
        any_task = true;
    }
    TEST_ASSERT(!any_task,
                std::string("Battery device excluded from polling: ") + addr_s);
  }

  RamsesAddress faked_fan = RamsesAddress::from_string("32:999999");
  poller.register_device(faked_fan, PollerDeviceType::FAN, 0, false, true);
  TEST_ASSERT(find_task(poller, faked_fan, 0x10E0) == nullptr,
              "Faked device excluded from polling");
  TEST_ASSERT(find_task(poller, hgi, 0x10E0) == nullptr,
              "HGI gateway excluded from polling");

  // OTB: 10E0 + 3EF0 + 12 OpenTherm Data-IDs (no 0x00)
  TEST_ASSERT(find_task(poller, otb, 0x10E0) != nullptr, "OTB has 10E0");
  TEST_ASSERT(find_task(poller, otb, 0x3EF0) != nullptr, "OTB has 3EF0");
  TEST_ASSERT(find_task(poller, otb, 0x3220, true, 0x00) == nullptr,
              "OTB strictly excludes OpenTherm Data-ID 0x00");
  TEST_ASSERT(find_task(poller, otb, 0x3220, true, 0x0E) == nullptr,
              "OTB strictly excludes write-only Data-ID 0x0E");
  for (uint8_t id : OpenThermPayload::POLL_DATA_IDS) {
    const auto *t = find_task(poller, otb, 0x3220, true, id);
    TEST_ASSERT(t != nullptr && t->interval_s == 3600 && t->payload_len == 5,
                "OTB polls Data-ID " + code_hex(id));
  }

  // UFC: 10E0 + 1F09
  TEST_ASSERT(find_task(poller, ufc, 0x10E0) &&
                  find_task(poller, ufc, 0x1F09)->interval_s == 3600,
              "UFC polls 10E0 (daily) and 1F09 (hourly)");

  // BDR: 10E0 only, default_rq_payload(1100, BDR) -> 00
  TEST_ASSERT(find_task(poller, bdr, 0x10E0) &&
                  find_task(poller, bdr, 0x1100) == nullptr,
              "BDR polls 10E0 only by default");
  uint8_t buf[8]{0};
  uint8_t len = 0;
  RamsesPoller::default_rq_payload(0x1100, PollerDeviceType::BDR, buf, len);
  TEST_ASSERT(len == 1 && buf[0] == 0x00,
              "1100 default_rq_payload for BDR is 00");

  // CO2 (32: sensor): 10E0 daily only
  TEST_ASSERT(find_task(poller, co2, 0x10E0)->interval_s == 86400 &&
                  find_task(poller, co2, 0x10D0) == nullptr,
              "CO2 32: sensor polls 10E0 daily without 10D0");
}

void test_fan_keepalive_swap_and_retry_cadence() {
  std::cout << "\n--- Testing FAN Keep-Alive 10D0 Swap & 120s Retry Cadence "
               "---\n";
  RamsesPoller poller;
  poller.set_enabled(true);
  RamsesAddress fan = RamsesAddress::from_string("32:155617");
  poller.register_device(fan, PollerDeviceType::FAN, 0);

  // 3150 must NEVER be polled on FAN
  TEST_ASSERT(find_task(poller, fan, 0x3150) == nullptr,
              "FAN never polls 3150");

  // Initial state: 10E0 keep-alive (600s, retry 120s), 10D0 daily (retry 0)
  const auto *t_10e0 = find_task(poller, fan, 0x10E0);
  const auto *t_10d0 = find_task(poller, fan, 0x10D0);
  TEST_ASSERT(t_10e0 && t_10e0->interval_s == 600 &&
                  t_10e0->retry_interval_s == 120,
              "FAN initial 10E0 keep-alive 600s with 120s retry");
  TEST_ASSERT(t_10d0 && t_10d0->interval_s == 86400 &&
                  t_10d0->retry_interval_s == 0,
              "FAN initial 10D0 daily re-probe without retry");

  // Receive initial broadcast so FAN is known & available
  poller.on_message(
      parse_msg("045  I --- 32:155617 63:262142 --:------ 31DA 003 000000"),
      10000);

  // Confirm 10D0 support via RP 10D0 -> roles swap immediately
  poller.on_message(
      parse_msg(
          "045 RP --- 32:155617 18:000730 --:------ 10D0 006 00B4B4C80000"),
      20000);
  t_10e0 = find_task(poller, fan, 0x10E0);
  t_10d0 = find_task(poller, fan, 0x10D0);
  TEST_ASSERT(t_10e0 && t_10e0->interval_s == 86400 &&
                  t_10e0->retry_interval_s == 0,
              "FAN after 10D0 RP: 10E0 drops to daily without retry");
  TEST_ASSERT(
      t_10d0 && t_10d0->interval_s == 600 && t_10d0->retry_interval_s == 120,
      "FAN after 10D0 RP: 10D0 swaps to 600s keep-alive with 120s retry");

  // Test retry cadence on missed keep-alive while FAN is available (< 900s):
  // Send 10D0 due at 120000ms (or 620000ms after swap: swap was at 20000 ->
  // interval 600s -> next_due = 620000ms)
  std::vector<RamsesMessage> sent;
  auto send_fn = [&](const RamsesMessage &m) {
    sent.push_back(m);
    return true;
  };

  // Keep FAN alive at t = 610000ms (< 900s from 620000ms)
  poller.on_message(
      parse_msg("045  I --- 32:155617 63:262142 --:------ 31D9 003 000000"),
      610000);
  TEST_ASSERT(poller.tick(620000, send_fn) == 1 &&
                  sent.back().opcode[0] == 0x10 &&
                  sent.back().opcode[1] == 0xD0,
              "FAN 10D0 keep-alive dispatches at 620000ms");

  // No reply arrives by 620000 + 120000 = 740000ms -> retry pulls next_due in!
  TEST_ASSERT(poller.tick(739999, send_fn) == 0,
              "FAN does not retry before 120s");
  TEST_ASSERT(poller.tick(740000, send_fn) == 1 &&
                  sent.back().opcode[0] == 0x10 &&
                  sent.back().opcode[1] == 0xD0,
              "FAN retries unanswered keep-alive at +120s (740000ms)");

  // Reply arrives at 745000ms -> restores regular 600s cadence (740000 + 600s)
  poller.on_message(
      parse_msg(
          "045 RP --- 32:155617 18:000730 --:------ 10D0 006 00B4B4C80000"),
      745000);
  TEST_ASSERT(poller.tick(860000, send_fn) == 0,
              "After reply, retry is cancelled (no poll at +120s)");
  t_10d0 = find_task(poller, fan, 0x10D0);
  TEST_ASSERT(t_10d0->next_due_ms == 740000ULL + 600000ULL,
              "After reply, next_due restored to full 600s interval");

  // Verify missed-poll timeout (300s) and cessation of retries once silent
  // >= 900s (from 745000ms -> unavailable at >= 1645000ms)
  TEST_ASSERT(poller.tick(1340000, send_fn) == 1,
              "Dispatches next regular 10D0 at 1340000ms");
  TEST_ASSERT(poller.tick(1460000, send_fn) == 1,
              "Retries while still within 900s heartbeat window (1460s)");
  // Verify missed-poll timeout (300s) and single-counting using CO2 (1 task:
  // 10E0)
  RamsesPoller miss_poller;
  miss_poller.set_enabled(true);
  RamsesAddress co2 = RamsesAddress::from_string("32:090174");
  miss_poller.register_device(co2, PollerDeviceType::CO2, 0);
  miss_poller.on_message(
      parse_msg("045  I --- 32:090174 --:------ 32:090174 1298 003 000258"), 1);
  TEST_ASSERT(miss_poller.tick(120000, send_fn) == 1, "CO2 10E0 poll fires");
  TEST_ASSERT(miss_poller.tick(419999, send_fn) == 0 &&
                  miss_poller.get_device(co2)->missed_polls == 0,
              "No missed poll before 300s timeout");
  miss_poller.tick(420000, send_fn);
  TEST_ASSERT(miss_poller.get_device(co2)->missed_polls == 1,
              "Missed poll counted once after 300s silence");
  miss_poller.tick(430000, send_fn);
  TEST_ASSERT(miss_poller.get_device(co2)->missed_polls == 1,
              "Same unanswered poll is not double-counted");
  miss_poller.on_message(
      parse_msg("045  I --- 32:090174 --:------ 32:090174 1298 003 000258"),
      431000);
  TEST_ASSERT(miss_poller.get_device(co2)->missed_polls == 0,
              "Device reply clears missed_polls to 0");

  // Verify FAN retries stop once unavailable (silent >= 900s)
  RamsesPoller avail_poller;
  avail_poller.set_enabled(true);
  avail_poller.register_device(fan, PollerDeviceType::FAN, 0);
  avail_poller.on_message(
      parse_msg("045  I --- 32:155617 63:262142 --:------ 31DA 003 000000"), 1);
  // Drain both startup tasks (10D0 at 120000ms, 10E0 at 120500ms)
  TEST_ASSERT(avail_poller.tick(120000, send_fn) == 1, "FAN task 1 fires");
  TEST_ASSERT(avail_poller.tick(120500, send_fn) == 1, "FAN task 2 fires");
  // At 120500 + 120000 = 240500ms, FAN was seen at 1ms (< 900s), so retry fires
  TEST_ASSERT(avail_poller.tick(240500, send_fn) == 1,
              "FAN retries at +120s while available (< 900s silent)");
  // At 240500 + 600000 = 840500ms, the regular 600s 10E0 poll is overdue;
  // dispatching it at 960000ms (after 900s silence) sets last_polled=960s and
  // regular next_due=1560s, WITHOUT scheduling a +120s retry at 1080000ms.
  TEST_ASSERT(avail_poller.tick(960000, send_fn) == 1,
              "Overdue regular 10E0 poll dispatches at 960000ms");
  TEST_ASSERT(avail_poller.tick(1080000, send_fn) == 0,
              "No +120s retry once FAN is unavailable (>= 900s silent)");
}

void test_rate_limit_backpressure_and_shadow_mode() {
  std::cout << "\n--- Testing 500ms Pacing, Backpressure, Shadow & MockSim "
               "---\n";
  MockRamsesEsp hub;
  hub.register_device(std::make_shared<MockOpenThermBridge>("10:048122"));
  RamsesPoller poller;
  poller.set_gateway_address(RamsesAddress::from_string("18:000730"));
  poller.register_device(RamsesAddress::from_string("10:048122"),
                         PollerDeviceType::OTB, 0);

  std::vector<RamsesMessage> sent_history;
  auto tx_cb = [&](const RamsesMessage &m) {
    sent_history.push_back(m);
    hub.inject_message(m);
    return true;
  };

  // Disabled -> 0 sent
  TEST_ASSERT(poller.tick(200000, tx_cb) == 0 && sent_history.empty(),
              "Disabled poller sends 0 packets");

  // Enable and test 500ms rate limit across 14 OTB tasks all due at 120000ms
  poller.set_enabled(true);
  uint64_t now = 120000;
  TEST_ASSERT(poller.tick(now, tx_cb) == 1, "First OTB task sent at 120000ms");
  TEST_ASSERT(poller.tick(now + 499, tx_cb) == 0,
              "Second task blocked at +499ms (< 500ms gap)");
  for (int i = 1; i < 14; ++i) {
    now += POLL_INTER_CMD_GAP_MS;
    TEST_ASSERT(poller.tick(now, tx_cb) == 1,
                "Paced OTB task dispatched at +500ms step");
  }
  TEST_ASSERT(sent_history.size() == 14,
              "All 14 OTB tasks dispatched in paced burst");
  TEST_ASSERT(poller.tick(now + 500, tx_cb) == 0,
              "No further OTB tasks due immediately after burst");

  // Backpressure (send_fn returns false): task remains due without advancing
  RamsesPoller bp_poller;
  bp_poller.set_enabled(true);
  RamsesAddress ufc = RamsesAddress::from_string("02:088037");
  bp_poller.register_device(ufc, PollerDeviceType::UFC, 0);
  TEST_ASSERT(
      bp_poller.tick(120000, [](const RamsesMessage &) { return false; }) == 0,
      "TX backpressure returns 0");
  TEST_ASSERT(find_task(bp_poller, ufc, 0x10E0)->next_due_ms == 120000 &&
                  !find_task(bp_poller, ufc, 0x10E0)->has_been_polled,
              "TX backpressure keeps task due for immediate retry");

  // Shadow mode advances due tasks without invoking TX
  RamsesPoller shadow_poller;
  shadow_poller.set_enabled(true);
  shadow_poller.set_shadow_mode(true);
  shadow_poller.register_device(ufc, PollerDeviceType::UFC, 0);
  bool called = false;
  TEST_ASSERT(shadow_poller.tick(120000,
                                 [&](const RamsesMessage &) {
                                   called = true;
                                   return true;
                                 }) == 1 &&
                  !called,
              "Shadow mode advances task without sending RF packet");
}

void test_gateway_mode_and_tcp_client_yield() {
  std::cout << "\n--- Testing Gateway Mode (0 Devices) & TCP Client Pause "
               "---\n";
  // 1. Enabled poller with no registered devices sends 0 packets (pure
  // gateway)
  RamsesPoller empty_poller;
  empty_poller.set_enabled(true);
  bool any_sent = false;
  TEST_ASSERT(empty_poller.tick(300000,
                                [&](const RamsesMessage &) {
                                  any_sent = true;
                                  return true;
                                }) == 0 &&
                  !any_sent,
              "Pure gateway mode (0 registered devices) sends 0 packets");

  // 2. TCP client connected pauses polling & missed-poll accounting, while
  //    keeping inbound message processing (e.g. 10D0 swap) active
  RamsesPoller poller;
  poller.set_enabled(true);
  RamsesAddress ufc = RamsesAddress::from_string("02:088037");
  RamsesAddress fan = RamsesAddress::from_string("32:155617");
  poller.register_device(ufc, PollerDeviceType::UFC, 0);
  poller.register_device(fan, PollerDeviceType::FAN, 0);

  std::vector<RamsesMessage> sent;
  auto tx_cb = [&](const RamsesMessage &m) {
    sent.push_back(m);
    return true;
  };

  // Poll 1 task at t=120s before TCP client connects
  TEST_ASSERT(poller.tick(120000, tx_cb) == 1 && sent.size() == 1,
              "Initial poll fires when no TCP client is connected");

  // TCP client connects -> is_active() becomes false, tick() sends nothing
  poller.set_tcp_client_connected(true);
  TEST_ASSERT(poller.is_tcp_client_connected() && !poller.is_active(),
              "Poller reports inactive while TCP client is connected");
  TEST_ASSERT(poller.tick(500000, tx_cb) == 0 && sent.size() == 1,
              "Due polls are suppressed while TCP client is connected");
  TEST_ASSERT(poller.get_device(fan)->missed_polls == 0 &&
                  poller.get_device(ufc)->missed_polls == 0,
              "Missed polls do not accrue while TCP client is connected");

  // Inbound RP 10D0 while TCP client connected still updates 10D0 swap
  poller.on_message(
      parse_msg(
          "045 RP --- 32:155617 18:000730 --:------ 10D0 006 00B4B4C80000"),
      505000);
  TEST_ASSERT(find_task(poller, fan, 0x10D0)->interval_s == 600,
              "Inbound RP 10D0 still swaps FAN schedule while TCP paused");

  // TCP client disconnects -> polling resumes immediately
  poller.set_tcp_client_connected(false);
  TEST_ASSERT(!poller.is_tcp_client_connected() && poller.is_active(),
              "Poller reports active again after TCP client disconnects");
  TEST_ASSERT(poller.tick(506000, tx_cb) == 1 && sent.size() == 2,
              "Overdue polls resume cleanly after TCP client disconnects");
}

static int dump_parity_json() {
  std::cout << "{\n";

  // 1. OpenTherm Data-ID parity across all 256 IDs
  bool refused_zero = !OpenThermPayload::encode_query_payload(0x00).has_value();
  std::cout << "  \"opentherm_refused_id_00\": "
            << (refused_zero ? "true" : "false") << ",\n";
  std::cout << "  \"opentherm_payloads\": {\n";
  for (int id = 1; id <= 255; ++id) {
    auto enc = OpenThermPayload::encode_query_payload(static_cast<uint8_t>(id));
    assert(enc.has_value());
    char key[4];
    snprintf(key, sizeof(key), "%02X", id);
    std::cout << "    \"" << key << "\": \"" << to_hex(enc->data(), enc->size())
              << "\"" << (id < 255 ? "," : "") << "\n";
  }
  std::cout << "  },\n";

  // 2. Device schedules parity across all device classes
  std::cout << "  \"schedules\": {\n";

  auto emit_poller_tasks = [&](const std::string &label, RamsesPoller &p,
                               bool trailing_comma) {
    std::cout << "    \"" << label << "\": [\n";
    const auto &tasks = p.get_tasks();
    size_t idx = 0;
    for (const auto &[k, t] : tasks) {
      char subkey_hex[4];
      snprintf(subkey_hex, sizeof(subkey_hex), "%02X", k.subkey);
      RamsesMessage msg = p.build_poll_message(t);
      std::cout << "      {"
                << "\"device_id\": \"" << k.device_addr.to_string() << "\", "
                << "\"opcode\": \"" << code_hex(k.opcode) << "\", "
                << "\"subkey\": "
                << (k.has_subkey ? ("\"" + std::string(subkey_hex) + "\"")
                                 : "null")
                << ", "
                << "\"interval_s\": " << t.interval_s << ", "
                << "\"startup_delay_s\": " << t.startup_delay_s << ", "
                << "\"retry_interval_s\": " << t.retry_interval_s << ", "
                << "\"payload_hex\": \"" << to_hex(t.payload, t.payload_len)
                << "\", "
                << "\"hgi80\": \"" << msg.to_hgi80() << "\""
                << "}" << (++idx < tasks.size() ? "," : "") << "\n";
    }
    std::cout << "    ]" << (trailing_comma ? "," : "") << "\n";
  };

  {
    RamsesPoller p;
    RamsesAddress ctl = RamsesAddress::from_string("01:145038");
    p.register_device(ctl, PollerDeviceType::CTL, 0);
    p.register_zone(ctl, 0, false, 0); // sensorless zone -> 30C9 + 000C active
    p.register_zone(ctl, 1, true, 0);  // sensor-bound zone -> pruned
    emit_poller_tasks("CTL", p, true);
  }
  {
    RamsesPoller p;
    p.register_device(RamsesAddress::from_string("10:048122"),
                      PollerDeviceType::OTB, 0);
    emit_poller_tasks("OTB", p, true);
  }
  {
    RamsesPoller p;
    p.register_device(RamsesAddress::from_string("02:088037"),
                      PollerDeviceType::UFC, 0);
    emit_poller_tasks("UFC", p, true);
  }
  {
    RamsesPoller p;
    p.register_device(RamsesAddress::from_string("13:123456"),
                      PollerDeviceType::BDR, 0);
    emit_poller_tasks("BDR", p, true);
  }
  {
    RamsesPoller p;
    p.register_device(RamsesAddress::from_string("32:155617"),
                      PollerDeviceType::FAN, 0);
    emit_poller_tasks("FAN_initial", p, true);
  }
  {
    RamsesPoller p;
    p.register_device(RamsesAddress::from_string("32:155617"),
                      PollerDeviceType::FAN, 0);
    p.on_message(
        parse_msg(
            "045 RP --- 32:155617 18:000730 --:------ 10D0 006 00B4B4C80000"),
        10);
    emit_poller_tasks("FAN_supports_10d0", p, true);
  }
  {
    RamsesPoller p;
    p.register_device(RamsesAddress::from_string("32:090174"),
                      PollerDeviceType::CO2, 0);
    emit_poller_tasks("CO2", p, true);
  }
  {
    RamsesPoller p;
    p.register_device(RamsesAddress::from_string("04:089123"),
                      PollerDeviceType::AUTO, 0);
    emit_poller_tasks("TRV", p, true);
  }
  {
    RamsesPoller p;
    p.register_device(RamsesAddress::from_string("22:012345"),
                      PollerDeviceType::AUTO, 0);
    emit_poller_tasks("THM", p, true);
  }
  {
    RamsesPoller p;
    p.register_device(RamsesAddress::from_string("07:012345"),
                      PollerDeviceType::AUTO, 0);
    emit_poller_tasks("DHW", p, true);
  }
  {
    RamsesPoller p;
    p.register_device(RamsesAddress::from_string("37:140340"),
                      PollerDeviceType::AUTO, 0);
    emit_poller_tasks("REM", p, true);
  }
  {
    RamsesPoller p;
    p.register_device(RamsesAddress::from_string("18:000730"),
                      PollerDeviceType::HGI, 0);
    emit_poller_tasks("HGI", p, false);
  }

  std::cout << "  }\n}\n";
  return 0;
}

int main(int argc, char **argv) {
  if (argc > 1 && std::string(argv[1]) == "--dump-parity") {
    return dump_parity_json();
  }

  std::cout << "========================================\n";
  std::cout << "Running RamsesPoller Unit Tests\n";
  std::cout << "========================================\n";

  test_ctl_schedules_and_zone_pruning();
  test_otb_ufc_bdr_co2_and_battery_exclusions();
  test_fan_keepalive_swap_and_retry_cadence();
  test_rate_limit_backpressure_and_shadow_mode();
  test_gateway_mode_and_tcp_client_yield();

  std::cout << "\n========================================\n";
  std::cout << "Results: " << tests_passed << "/" << tests_run
            << " tests passed.\n";
  std::cout << "========================================\n";

  return (tests_passed == tests_run) ? 0 : 1;
}
