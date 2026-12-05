#include "components/ramses_devices/ramses_climate.h"
#include "components/ramses_esp/ramses_decoder.h"
#include <array>
#include <cassert>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

using namespace esphome;
using namespace esphome::climate;
using namespace esphome::ramses_esp;
using namespace esphome::ramses_devices;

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
  } while (0)

static RamsesMessage parse_msg(const std::string &hgi80) {
  RamsesMessage msg;
  msg.from_hgi80(hgi80);
  return msg;
}

void test_climate_rx_temperature_and_setpoint() {
  std::cout << "\n--- Testing RamsesClimate RX (Temperature & Setpoint) ---\n";
  RamsesClimate zone0;
  zone0.set_controller_address("01:145678");
  zone0.set_zone_index(0);

  RamsesClimate zone1;
  zone1.set_controller_address("01:145678");
  zone1.set_zone_index(1);

  // Broadcast 30C9: Zone 0 = 21.20 C, Zone 1 = 18.50 C
  RamsesMessage temp_msg = parse_msg(
      "045  I --- 01:145678 --:------ 01:145678 30C9 006 00084801073A");
  zone0.on_message(temp_msg);
  zone1.on_message(temp_msg);

  TEST_ASSERT(std::abs(zone0.current_temperature - 21.20f) < 0.01f,
              "Zone 0 current temperature is 21.20 C");
  TEST_ASSERT(std::abs(zone1.current_temperature - 18.50f) < 0.01f,
              "Zone 1 current temperature is 18.50 C");

  // Broadcast 2309: Zone 0 = 21.00 C
  RamsesMessage sp_msg =
      parse_msg("045  I --- 01:145678 --:------ 01:145678 2309 003 000834");
  zone0.on_message(sp_msg);
  TEST_ASSERT(std::abs(zone0.target_temperature - 21.00f) < 0.01f,
              "Zone 0 target setpoint is 21.00 C");
}

void test_climate_rx_system_mode_and_demand() {
  std::cout
      << "\n--- Testing RamsesClimate RX (System Mode & Heat Demand) ---\n";
  RamsesClimate climate;
  climate.set_controller_address("01:145678");
  climate.set_zone_index(0);

  // 2E04 System mode: AWAY mode (mode=3)
  RamsesMessage away_msg = parse_msg(
      "045  I --- 01:145678 --:------ 01:145678 2E04 008 0300000000000000");
  climate.on_message(away_msg);
  TEST_ASSERT(climate.mode == CLIMATE_MODE_HEAT, "Climate mode is HEAT");
  TEST_ASSERT(climate.preset.has_value() &&
                  *climate.preset == CLIMATE_PRESET_AWAY,
              "Climate preset is AWAY");

  // 2E04 System mode: OFF mode (mode=1)
  RamsesMessage off_msg = parse_msg(
      "045  I --- 01:145678 --:------ 01:145678 2E04 008 0100000000000000");
  climate.on_message(off_msg);
  TEST_ASSERT(climate.mode == CLIMATE_MODE_OFF, "Climate mode is OFF");

  // 3150 Heat demand: 45% -> action HEATING
  RamsesMessage demand_msg =
      parse_msg("045  I --- 01:145678 --:------ 01:145678 3150 002 005A");
  climate.on_message(demand_msg);
  TEST_ASSERT(climate.action == CLIMATE_ACTION_HEATING,
              "Climate action is HEATING");

  // 3150 Heat demand: 0% -> action IDLE
  RamsesMessage idle_msg =
      parse_msg("045  I --- 01:145678 --:------ 01:145678 3150 002 0000");
  climate.on_message(idle_msg);
  TEST_ASSERT(climate.action == CLIMATE_ACTION_IDLE, "Climate action is IDLE");
}

void test_climate_control_tx() {
  std::cout << "\n--- Testing RamsesClimate Control (TX Commands) ---\n";
  RamsesClimate climate;
  climate.set_controller_address("01:145678");
  climate.set_zone_index(0);

  // Test setpoint change via climate call
  auto call = climate.make_call();
  call.set_target_temperature(22.5f);
  call.perform();

  TEST_ASSERT(std::abs(climate.target_temperature - 22.5f) < 0.01f,
              "Target temp updated to 22.5 C");

  // Verify write packet encoding
  RamsesAddress hgi_src = RamsesAddress::from_string("18:005612");
  RamsesAddress ctl = RamsesAddress::from_string("01:145678");
  RamsesMessage sp_write =
      SetpointPayload::encode_write(hgi_src, ctl, 0, 22.5f);
  TEST_ASSERT(sp_write.type == RAMSES_MSG_W,
              "Setpoint write message type is W");
  TEST_ASSERT(sp_write.opcode[0] == 0x23 && sp_write.opcode[1] == 0x09,
              "Opcode is 2309");

  // Verify system mode write packet encoding
  RamsesMessage away_write =
      SystemModePayload::encode_write(hgi_src, ctl, SystemMode::AWAY);
  TEST_ASSERT(away_write.type == RAMSES_MSG_W,
              "System mode write message type is W");
  TEST_ASSERT(away_write.opcode[0] == 0x2E && away_write.opcode[1] == 0x04,
              "Opcode is 2E04");
  TEST_ASSERT(away_write.payload[0] == 0x03, "Payload has AWAY mode (0x03)");

  auto preset_call = climate.make_call();
  preset_call.set_preset(CLIMATE_PRESET_ECO);
  preset_call.perform();
  TEST_ASSERT(climate.preset.has_value() &&
                  *climate.preset == CLIMATE_PRESET_ECO,
              "ECO preset is applied locally");

  auto combined_call = climate.make_call();
  combined_call.set_target_temperature(19.5f);
  combined_call.set_mode(CLIMATE_MODE_OFF);
  combined_call.set_preset(CLIMATE_PRESET_AWAY);
  combined_call.perform();
  TEST_ASSERT(std::abs(climate.target_temperature - 19.5f) < 0.01f,
              "Combined call updates target temperature");
  TEST_ASSERT(climate.mode == CLIMATE_MODE_OFF, "Combined call updates mode");
  TEST_ASSERT(climate.preset.has_value() &&
                  *climate.preset == CLIMATE_PRESET_AWAY,
              "Combined call updates preset");
}

void test_climate_rx_ignores_other_zones_and_unavailable_values() {
  std::cout << "\n--- Testing RamsesClimate RX Filtering and Unavailable "
               "Values ---\n";
  RamsesClimate climate;
  climate.set_controller_address("01:145678");
  climate.set_zone_index(15);

  RamsesMessage other_zone =
      parse_msg("045  I --- 01:145678 --:------ 01:145678 30C9 003 000834");
  climate.on_message(other_zone);
  TEST_ASSERT(std::isnan(climate.current_temperature),
              "Other zone temperature is ignored");

  RamsesMessage selected_zone =
      parse_msg("045  I --- 01:145678 --:------ 01:145678 30C9 048 "
                "0008340108340208340308340408340508340608340708340808340908340A"
                "08340B08340C08340D08340E08340F0834");
  climate.on_message(selected_zone);
  TEST_ASSERT(std::abs(climate.current_temperature - 21.0f) < 0.01f,
              "Configured zone temperature is accepted");

  RamsesMessage unavailable =
      parse_msg("045  I --- 01:145678 --:------ 01:145678 30C9 003 0F7FFF");
  climate.on_message(unavailable);
  TEST_ASSERT(std::abs(climate.current_temperature - 21.0f) < 0.01f,
              "Unavailable temperature preserves the previous state");
}

void test_climate_traits_and_live_temperatures() {
  std::cout << "\n--- Testing RamsesClimate Current Temperature Capability and "
               "Live Frames ---\n";
  std::array<RamsesClimate, 4> zones;
  for (unsigned i = 0; i < zones.size(); ++i) {
    zones[i].set_controller_address("01:067539");
    zones[i].set_zone_index(i);
    TEST_ASSERT(zones[i].traits().has_feature_flags(
                    CLIMATE_SUPPORTS_CURRENT_TEMPERATURE),
                "Traits declare current temperature support");
    TEST_ASSERT(std::isnan(zones[i].current_temperature),
                "Initial current temperature is unknown (NAN)");
    TEST_ASSERT(zones[i].get_publish_count() == 0,
                "No temperature has been published initially");
  }
  const auto invalid =
      parse_msg("I --- 01:067539 --:------ 01:067539 30C9 003 007FFF");
  const auto disabled =
      parse_msg("I --- 01:067539 --:------ 01:067539 30C9 003 007EFF");
  zones[0].on_message(invalid);
  zones[0].on_message(disabled);
  TEST_ASSERT(std::isnan(zones[0].current_temperature) &&
                  zones[0].get_publish_count() == 0,
              "Unavailable values before the first measurement preserve NAN "
              "without publishing");

  const auto aggregate = parse_msg(
      "I --- 01:067539 --:------ 01:067539 30C9 012 0008EF0108DB0208E1030936");
  const std::array<float, 4> expected{22.87f, 22.67f, 22.73f, 23.58f};
  for (unsigned i = 0; i < zones.size(); ++i) {
    zones[i].on_message(aggregate);
    TEST_ASSERT(
        std::abs(zones[i].current_temperature - expected[i]) < 0.001f,
        "Aggregate 30C9 updates the matching zone to its exact temperature");
    TEST_ASSERT(zones[i].get_publish_count() == 1 && zones[i].has_state(),
                "Each matching aggregate measurement publishes once");
  }
  const auto rp =
      parse_msg("RP --- 01:067539 18:000730 --:------ 30C9 003 0008DB");
  for (auto &zone : zones)
    zone.on_message(rp);
  TEST_ASSERT(std::abs(zones[0].current_temperature - 22.67f) < 0.001f &&
                  zones[0].get_publish_count() == 2,
              "Individual RP updates and publishes zone 0");
  for (unsigned i = 1; i < zones.size(); ++i) {
    TEST_ASSERT(
        std::abs(zones[i].current_temperature - expected[i]) < 0.001f &&
            zones[i].get_publish_count() == 1,
        "Individual RP leaves other zones and publication counts unchanged");
  }
  const auto hr92 =
      parse_msg("I --- 04:092791 --:------ 04:092791 30C9 003 0008DB");
  for (auto &zone : zones)
    zone.on_message(hr92);
  for (unsigned i = 0; i < zones.size(); ++i) {
    TEST_ASSERT(
        zones[i].get_publish_count() == (i == 0 ? 2 : 1),
        "Unmapped HR92 is ignored by controller-addressed climate entities");
    TEST_ASSERT(std::abs(zones[i].current_temperature -
                         (i == 0 ? 22.67f : expected[i])) < 0.001f,
                "Unmapped HR92 does not alter any zone temperature");
  }
  zones[0].on_message(invalid);
  zones[0].on_message(disabled);
  TEST_ASSERT(
      std::abs(zones[0].current_temperature - 22.67f) < 0.001f &&
          zones[0].get_publish_count() == 2,
      "7FFF and 7EFF preserve the last valid measurement without publishing");
  zones[0].on_message(
      parse_msg("I --- 01:067539 --:------ 01:067539 30C9 003 000000"));
  TEST_ASSERT(zones[0].current_temperature == 0.0f &&
                  zones[0].get_publish_count() == 3,
              "A real zero Celsius measurement is valid and published");
  zones[0].on_message(
      parse_msg("I --- 01:067539 --:------ 01:067539 30C9 003 00FF9C"));
  TEST_ASSERT(zones[0].current_temperature == -1.0f &&
                  zones[0].get_publish_count() == 4,
              "Signed big-endian negative temperature is valid and published");

  const auto setpoints = parse_msg(
      "I --- 01:067539 --:------ 01:067539 2309 012 0008FC0108FC0208CA03092E");
  const std::array<float, 4> targets{23.0f, 23.0f, 22.5f, 23.5f};
  for (unsigned i = 0; i < zones.size(); ++i) {
    zones[i].on_message(setpoints);
    TEST_ASSERT(std::abs(zones[i].target_temperature - targets[i]) < 0.001f,
                "2309 setpoints continue to update the correct zone");
    TEST_ASSERT(std::abs(zones[i].current_temperature -
                         (i == 0 ? -1.0f : expected[i])) < 0.001f,
                "Setpoint updates preserve measured temperatures");
  }
  const auto mode = parse_msg(
      "I --- 01:067539 --:------ 01:067539 2E04 008 0000000000000000");
  for (auto &zone : zones) {
    const auto before = zone.get_publish_count();
    zone.on_message(mode);
    TEST_ASSERT(zone.mode == CLIMATE_MODE_HEAT &&
                    zone.get_publish_count() == before + 1,
                "2E04 still updates HEAT mode and publishes");
  }
}

int main() {
  std::cout << "========================================\n";
  std::cout << "Running Ramses Climate Platform Unit Tests\n";
  std::cout << "========================================\n";

  test_climate_traits_and_live_temperatures();
  test_climate_rx_temperature_and_setpoint();
  test_climate_rx_system_mode_and_demand();
  test_climate_control_tx();
  test_climate_rx_ignores_other_zones_and_unavailable_values();

  std::cout << "\n========================================\n";
  std::cout << "Results: " << tests_passed << "/" << tests_run
            << " tests passed.\n";
  std::cout << "========================================\n";

  return (tests_passed == tests_run) ? 0 : 1;
}
