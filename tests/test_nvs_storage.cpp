#include "components/ramses_devices/ramses_climate.h"
#include "components/ramses_devices/ramses_devices.h"
#include "components/ramses_devices/ramses_fan.h"
#include "components/ramses_devices/ramses_water_heater.h"
#include "components/ramses_discovery/ramses_discovery.h"
#include "components/ramses_discovery/ramses_nvs_storage.h"
#include "esphome/core/application.h"
#include <cassert>
#include <iostream>

using namespace esphome;
using namespace esphome::ramses_discovery;

Application esphome::App;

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

void test_nvs_save_load_clear() {
  std::cout << "\n--- Testing RAMSES NVS Save / Load / Clear ---\n";
  auto &nvs = RamsesNvsStorage::instance();

  nvs.clear_config();
  TEST_ASSERT(!nvs.has_config(), "NVS has no config initially");
  TEST_ASSERT(nvs.load_config().empty(), "Loaded empty string initially");

  std::string test_json =
      R"({"version":1,"devices":[{"address":"01:145678","type":"controller","name":"Evohome"}]})";
  bool saved = nvs.save_config(test_json);
  TEST_ASSERT(saved, "Successfully saved config to NVS mock");
  TEST_ASSERT(nvs.has_config(), "NVS reports has_config() true");
  TEST_ASSERT(nvs.load_config() == test_json,
              "Loaded config matches saved string");

  nvs.clear_config();
  TEST_ASSERT(!nvs.has_config(), "Config erased successfully");
  TEST_ASSERT(nvs.load_config().empty(), "Loaded string is empty after clear");
}

void test_dynamic_entity_instantiation() {
  std::cout << "\n--- Testing Dynamic Entity Factory from JSON Config ---\n";
  App.clear_entities();
  auto &nvs = RamsesNvsStorage::instance();

  std::string complex_json = R"({
    "version": 1,
    "devices": [
      {
        "address": "01:145678",
        "type": "controller",
        "name": "Main Heating",
        "zones": [
          { "index": 0, "name": "Living Room", "climate": true, "temp": true, "setpoint": true },
          { "index": 1, "name": "Master Bed", "climate": true, "temp": true, "setpoint": true }
        ],
        "dhw": true
      },
      {
        "address": "32:155617",
        "type": "hvac",
        "name": "MVHR Unit",
        "scheme": "orcon",
        "fan": true,
        "co2": true,
        "indoor_humidity": true,
        "bypass_position": true,
        "filter_remaining_days": true,
        "filter_alarm": true
      },
      {
        "address": "04:089123",
        "type": "trv",
        "name": "Radiator TRV",
        "heat_demand": true,
        "battery_level": true,
        "battery_low": true
      },
      {
        "address": "10:045678",
        "type": "opentherm",
        "name": "Boiler Bridge",
        "opentherm_modulation": true,
        "flame_active": true,
        "flow_temperature": true
      },
      {
        "address": "13:123456",
        "type": "relay",
        "name": "Zone Relay",
        "relay_demand": true
      },
      {
        "address": "18:005612",
        "type": "sensor",
        "name": "Outside Sensor",
        "outdoor_temperature": true
      },
      {
        "address": "02:088017",
        "type": "ufc",
        "name": "UFH Controller",
        "zones": [
          { "index": 225, "name": "Circuit E1", "temp": true }
        ],
        "heat_demand": true,
        "ufh_min_temp": true
      }
    ]
  })";

  size_t count = nvs.instantiate_from_json(complex_json, nullptr);
  TEST_ASSERT(count > 0, "Entities successfully instantiated");
  TEST_ASSERT(nvs.is_configured(), "NVS Storage marked as configured");
  TEST_ASSERT(nvs.get_entity_count() == count, "Entity count matches");
  TEST_ASSERT(nvs.is_device_configured("01:145678"),
              "Controller 01:145678 is configured");
  TEST_ASSERT(nvs.is_device_configured("32:155617"),
              "MVHR 32:155617 is configured");
  TEST_ASSERT(nvs.is_device_configured("02:088017"),
              "UFC 02:088017 is configured");
  TEST_ASSERT(!nvs.is_device_configured("99:999999"),
              "Unknown 99:999999 is NOT configured");
  std::cout << "  Instantiated " << count
            << " dynamic Home Assistant entities.\n";
}

void test_slot_capacity_limits() {
  std::cout << "\n--- Testing Entity Slot Capacity Guards & Stats ---\n";
  App.clear_entities();
  auto &nvs = RamsesNvsStorage::instance();

  // Simulate 2 static YAML sensors registered prior to NVS loading
  App.sensors_.push_back(nullptr);
  App.sensors_.push_back(nullptr);

  // Build an oversized installation: 12 zones (24 sensors + 12 climates) +
  // 40 TRVs (80 sensors + 40 binary sensors) = 104 dynamic sensors + 40 binary
  std::string big_json =
      R"({"version":1,"devices":[{"address":"01:145678","type":"controller","name":"Evohome","zones":[)";
  for (int z = 0; z < 12; z++) {
    if (z > 0)
      big_json += ",";
    big_json += R"({"index":)" + std::to_string(z) + R"(,"name":"Zone )" +
                std::to_string(z) +
                R"(","climate":true,"temp":true,"setpoint":true})";
  }
  big_json += R"(],"dhw":true})";
  for (int t = 1; t <= 40; t++) {
    char addr[16];
    snprintf(addr, sizeof(addr), "04:%06d", t);
    big_json += R"(,{"address":")" + std::string(addr) +
                R"(","type":"trv","name":"TRV )" + std::to_string(t) + R"("})";
  }
  big_json += "]}";

  size_t count = nvs.instantiate_from_json(big_json, nullptr);
  const auto stats = nvs.get_slot_stats();

  TEST_ASSERT(stats.sensor.limit == 96, "Default sensor slot limit is 96");
  TEST_ASSERT(stats.sensor.static_used == 2,
              "Static sensor count accounts for 2 pre-existing YAML sensors");
  TEST_ASSERT(App.get_sensors().size() == 96,
              "App sensors capped cleanly at 96 without overflow");
  TEST_ASSERT(stats.sensor.used == 96, "Sensor slot stats report 96 used");
  TEST_ASSERT(stats.sensor.dropped == 10,
              "Sensor slot stats report 10 dropped sensors (104 + 2 - 96)");

  TEST_ASSERT(stats.binary_sensor.limit == 32,
              "Default binary_sensor slot limit is 32");
  TEST_ASSERT(App.get_binary_sensors().size() == 32,
              "App binary_sensors capped cleanly at 32 without overflow");
  TEST_ASSERT(stats.binary_sensor.dropped == 8,
              "Binary sensor slot stats report 8 dropped (40 - 32)");

  TEST_ASSERT(App.get_climates().size() == 12,
              "All 12 Evohome zone climates registered");
  TEST_ASSERT(App.get_water_heaters().size() == 1,
              "DHW water_heater registered");
  TEST_ASSERT(nvs.get_dropped_count() == 18,
              "Total dropped entity count is 18");
  TEST_ASSERT(count == 94 + 32 + 12 + 1,
              "Returned dynamic count excludes dropped and static entities");
}

int main() {
  std::cout << "========================================\n";
  std::cout << "Running RAMSES NVS & Dynamic Entity Tests\n";
  std::cout << "========================================\n";

  test_nvs_save_load_clear();
  test_dynamic_entity_instantiation();
  test_slot_capacity_limits();

  std::cout << "\n========================================\n";
  std::cout << "Results: " << tests_passed << "/" << tests_run
            << " tests passed.\n";
  std::cout << "========================================\n";

  return (tests_passed == tests_run) ? 0 : 1;
}
