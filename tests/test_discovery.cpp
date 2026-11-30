#include "components/ramses_discovery/ramses_discovery.h"
#include "components/ramses_esp/ramses_decoder.h"
#include "components/ramses_esp/ramses_poller.h"
#include "esphome/core/application.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace esphome;
using namespace esphome::ramses_esp;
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

static std::string extract_hgi80_frame(const std::string &line) {
  size_t hash_pos = line.find('#');
  std::string cleaned =
      (hash_pos != std::string::npos) ? line.substr(0, hash_pos) : line;

  size_t start = cleaned.find_first_not_of(" \t\r\n");
  if (start == std::string::npos)
    return "";
  size_t end = cleaned.find_last_not_of(" \t\r\n");
  cleaned = cleaned.substr(start, end - start + 1);

  if (cleaned.empty())
    return "";

  if (cleaned.size() > 27 && (cleaned[4] == '-' || cleaned[10] == 'T')) {
    size_t space_pos = cleaned.find(' ');
    if (space_pos != std::string::npos) {
      cleaned = cleaned.substr(space_pos + 1);
      size_t s2 = cleaned.find_first_not_of(" \t\r\n");
      if (s2 != std::string::npos) {
        cleaned = cleaned.substr(s2);
      }
    }
  }
  return cleaned;
}

static RamsesMessage parse_msg(const std::string &hgi80) {
  RamsesMessage msg;
  msg.from_hgi80(hgi80);
  return msg;
}

static std::string find_corpus_file(const std::string &rel_path) {
  std::vector<std::string> prefixes = {
      "fixtures/corpus/", "../fixtures/corpus/", "tests/fixtures/corpus/",
      "../../tests/fixtures/corpus/",
      "../ramses_rf/tests/tests_rf/data_driven/"};
  for (const auto &p : prefixes) {
    std::string full = p + rel_path;
    if (fs::exists(full))
      return full;
  }
  return "";
}

void test_passive_discovery() {
  std::cout << "\n--- Testing RamsesDiscovery Synthetic Ingestion ---\n";
  RamsesDiscoveryComponent discovery;

  // 1. Controller packets
  discovery.on_message(parse_msg(
      "045  I --- 01:145678 --:------ 01:145678 30C9 006 00084801073A"));
  discovery.on_message(
      parse_msg("045  I --- 01:145678 --:------ 01:145678 2309 003 00079E"));
  discovery.on_message(
      parse_msg("045 RP --- 01:145678 18:005612 --:------ 0004 022 "
                "00004C6F756E67650000000000000000000000000000"));
  discovery.on_message(
      parse_msg("045  I --- 01:145678 --:------ 01:145678 1260 003 000837"));

  // 2. HVAC Fan packets
  discovery.on_message(
      parse_msg("045  I --- 32:155617 --:------ 32:155617 22F1 003 0002FF"));
  discovery.on_message(
      parse_msg("045 RP --- 32:155617 18:005612 --:------ 10E0 038 "
                "00000000000067000000000000000000000000000000000000000000000000"
                "00000000000000"));
  discovery.on_message(parse_msg(
      "045 RP --- 32:155617 18:005612 --:------ 10D0 006 00B4B4C80000"));

  // 3. TRV packets
  discovery.on_message(
      parse_msg("045  I --- 04:089123 --:------ 01:145678 3150 002 0046"));
  discovery.on_message(
      parse_msg("045  I --- 04:089123 --:------ 04:089123 1060 003 005801"));

  // 4. OpenTherm packets
  discovery.on_message(parse_msg(
      "045  I --- 10:045678 --:------ 10:045678 3220 005 0008005000"));

  const auto &devices = discovery.get_devices();
  TEST_ASSERT(devices.size() == 4, "Discovered 4 distinct devices");

  // Verify Controller
  TEST_ASSERT(devices.count("01:145678") == 1,
              "Controller 01:145678 discovered");
  const auto &ctl = devices.at("01:145678");
  TEST_ASSERT(ctl.device_type == "controller", "Device type is controller");
  TEST_ASSERT(ctl.zones.size() == 2, "Controller has 2 zones");
  TEST_ASSERT(ctl.zones.at(0).name == "Lounge", "Zone 0 name is 'Lounge'");
  TEST_ASSERT(ctl.has_dhw == true, "Controller has DHW enabled");

  // Verify HVAC Unit
  TEST_ASSERT(devices.count("32:155617") == 1,
              "HVAC Unit 32:155617 discovered");
  const auto &hvac = devices.at("32:155617");
  TEST_ASSERT(hvac.is_hvac == true, "HVAC flag is true");
  TEST_ASSERT(hvac.oem_name == "orcon", "OEM Scheme identified as 'orcon'");

  // Verify TRV
  TEST_ASSERT(devices.count("04:089123") == 1, "TRV 04:089123 discovered");
  const auto &trv = devices.at("04:089123");
  TEST_ASSERT(trv.device_type == "trv", "Device type is trv");

  // Verify OpenTherm
  TEST_ASSERT(devices.count("10:045678") == 1,
              "OpenTherm 10:045678 discovered");
  const auto &ot = devices.at("10:045678");
  TEST_ASSERT(ot.device_type == "opentherm", "Device type is opentherm");
}

void test_yaml_generation() {
  std::cout << "\n--- Testing Auto-Generated YAML Output ---\n";
  RamsesDiscoveryComponent discovery;

  discovery.on_message(parse_msg(
      "045  I --- 01:145678 --:------ 01:145678 30C9 006 00084801073A"));
  discovery.on_message(
      parse_msg("045 RP --- 01:145678 18:005612 --:------ 0004 022 "
                "00004C6F756E67650000000000000000000000000000"));
  discovery.on_message(
      parse_msg("045  I --- 01:145678 --:------ 01:145678 1260 003 000837"));
  discovery.on_message(
      parse_msg("045  I --- 32:155617 --:------ 32:155617 22F1 003 0002FF"));
  discovery.on_message(
      parse_msg("045 RP --- 32:155617 18:005612 --:------ 10E0 038 "
                "00000000000067000000000000000000000000000000000000000000000000"
                "00000000000000"));
  discovery.on_message(
      parse_msg("045  I --- 04:089123 --:------ 01:145678 3150 002 0046"));
  discovery.on_message(parse_msg(
      "045  I --- 10:045678 --:------ 10:045678 3220 005 0008005000"));

  std::string yaml = discovery.generate_yaml();

  TEST_ASSERT(yaml.find("devices:") != std::string::npos,
              "YAML contains esphome devices list");
  TEST_ASSERT(yaml.find("- id: ramses_01_145678") != std::string::npos,
              "YAML contains controller subdevice declaration");
  TEST_ASSERT(yaml.find("name: \"Evohome Controller 01:145678\"") !=
                  std::string::npos,
              "YAML contains controller subdevice name");
  TEST_ASSERT(yaml.find("- id: ramses_32_155617") != std::string::npos,
              "YAML contains HVAC subdevice declaration");
  TEST_ASSERT(yaml.find("climate:") != std::string::npos,
              "YAML contains climate platform");
  TEST_ASSERT(yaml.find("name: \"Lounge Heating\"") != std::string::npos,
              "YAML contains 'Lounge Heating'");
  TEST_ASSERT(yaml.find("controller_address: \"01:145678\"") !=
                  std::string::npos,
              "YAML contains controller address");
  TEST_ASSERT(yaml.find("device_id: ramses_01_145678") != std::string::npos,
              "YAML contains controller device_id");
  TEST_ASSERT(yaml.find("water_heater:") != std::string::npos,
              "YAML contains water_heater platform");
  TEST_ASSERT(yaml.find("fan:") != std::string::npos,
              "YAML contains fan platform");
  TEST_ASSERT(yaml.find("device_id: ramses_32_155617") != std::string::npos,
              "YAML contains fan device_id");
  TEST_ASSERT(yaml.find("scheme: orcon") != std::string::npos,
              "YAML contains scheme: orcon");
  TEST_ASSERT(yaml.find("sensor:") != std::string::npos,
              "YAML contains sensor platform");
  TEST_ASSERT(yaml.find("device_id: ramses_04_089123") != std::string::npos,
              "YAML contains TRV device_id");
  TEST_ASSERT(yaml.find("device_id: ramses_10_045678") != std::string::npos,
              "YAML contains OpenTherm device_id");
  TEST_ASSERT(yaml.find("binary_sensor:") != std::string::npos,
              "YAML contains binary_sensor platform");
}

void test_real_world_system_logs() {
  std::cout
      << "\n--- Testing Discovery Against Real-World Evohome System Log ---\n";
  std::string log_file = find_corpus_file("systems/heat_zxdavb/packet.log");
  if (log_file.empty()) {
    std::cout << "  [SKIP] heat_zxdavb/packet.log not found\n";
    return;
  }

  std::ifstream infile(log_file);
  TEST_ASSERT(infile.is_open(), "Opened heat_zxdavb/packet.log");

  RamsesDiscoveryComponent discovery;
  std::string line;
  int packet_count = 0;
  while (std::getline(infile, line)) {
    std::string frame = extract_hgi80_frame(line);
    if (frame.empty())
      continue;
    RamsesMessage msg;
    if (msg.from_hgi80(frame)) {
      discovery.on_message(msg);
      packet_count++;
    }
  }

  std::cout << "  Ingested " << packet_count
            << " packets from real system log.\n";
  const auto &devices = discovery.get_devices();
  TEST_ASSERT(devices.size() >= 5, "Discovered multiple real-world devices");
  TEST_ASSERT(devices.count("01:145038") == 1,
              "Discovered controller 01:145038");

  const auto &ctl = devices.at("01:145038");
  TEST_ASSERT(ctl.device_type == "controller",
              "Identified as Evohome controller");

  // Verify TRVs in the installation
  bool has_trv = false;
  for (const auto &kv : devices) {
    if (kv.second.device_type == "trv") {
      has_trv = true;
      break;
    }
  }
  TEST_ASSERT(has_trv, "Discovered TRV radiator valves in topology");

  std::string yaml = discovery.generate_yaml();
  TEST_ASSERT(
      yaml.find("climate:") != std::string::npos ||
          yaml.find("sensor:") != std::string::npos,
      "Generated valid ESPHome configuration from real-world packet stream");
}

void test_real_world_opentherm_log() {
  std::cout << "\n--- Testing Discovery Against Real-World OpenTherm System "
               "Log ---\n";
  std::string log_file = find_corpus_file("systems/heat_otb_00/packet.log");
  if (log_file.empty()) {
    std::cout << "  [SKIP] heat_otb_00/packet.log not found\n";
    return;
  }

  std::ifstream infile(log_file);
  TEST_ASSERT(infile.is_open(), "Opened heat_otb_00/packet.log");

  RamsesDiscoveryComponent discovery;
  std::string line;
  while (std::getline(infile, line)) {
    std::string frame = extract_hgi80_frame(line);
    if (frame.empty())
      continue;
    RamsesMessage msg;
    if (msg.from_hgi80(frame)) {
      discovery.on_message(msg);
    }
  }

  const auto &devices = discovery.get_devices();
  TEST_ASSERT(devices.count("10:048122") == 1,
              "Discovered OpenTherm Bridge 10:048122");
  const auto &ot = devices.at("10:048122");
  TEST_ASSERT(ot.device_type == "opentherm", "Identified as OpenTherm Bridge");
}

void test_hopper_d375_discovery() {
  std::cout << "\n--- Testing Hopper D375 HRU Auto-Discovery ---\n";
  RamsesDiscoveryComponent discovery;

  // Hopper D375 VMD-02RPS54 fingerprint and fan status
  discovery.on_message(
      parse_msg("068  I --- 32:137527 63:262142 --:------ 10E0 038 "
                "000001C84F0E0A6AFEFFFFFFFFFF0B0C07E1564D442D303252505335340000"
                "00000000000000"));
  discovery.on_message(
      parse_msg("072  I --- 32:137527 --:------ 32:137527 22F1 003 0002FF"));

  const auto &devices = discovery.get_devices();
  TEST_ASSERT(devices.count("32:137527") == 1,
              "Discovered Hopper D375 HRU 32:137527");
  const auto &hvac = devices.at("32:137527");
  TEST_ASSERT(hvac.is_hvac == true, "Identified as HVAC unit");
  TEST_ASSERT(hvac.oem_name == "hopper",
              "Hopper D375 mapped to 'hopper' scheme");

  std::string yaml = discovery.generate_yaml();
  TEST_ASSERT(yaml.find("devices:") != std::string::npos,
              "YAML contains esphome devices list");
  TEST_ASSERT(yaml.find("- id: ramses_32_137527") != std::string::npos,
              "YAML contains Hopper D375 subdevice declaration");
  TEST_ASSERT(yaml.find("fan:") != std::string::npos,
              "YAML contains fan platform");
  TEST_ASSERT(yaml.find("device_address: \"32:137527\"") != std::string::npos,
              "YAML contains Hopper D375 address");
  TEST_ASSERT(yaml.find("device_id: ramses_32_137527") != std::string::npos,
              "YAML contains Hopper D375 device_id");
  TEST_ASSERT(yaml.find("scheme: hopper") != std::string::npos,
              "YAML specifies scheme: hopper");
}

void test_json_generation_and_device_yaml() {
  std::cout
      << "\n--- Testing Discovery JSON & Per-Device YAML Generation ---\n";
  RamsesDiscoveryComponent discovery;

  // 1. Controller with zone
  discovery.on_message(
      parse_msg("064  I --- 01:145678 --:------ 01:145678 0005 004 00080000"));
  discovery.on_message(
      parse_msg("064  I --- 01:145678 --:------ 01:145678 0004 022 "
                "00004C6976696E6720526F6F6D000000000000000000"));
  discovery.on_message(
      parse_msg("064  I --- 01:145678 --:------ 01:145678 30C9 003 000850"));

  // 2. MVHR Unit
  discovery.on_message(
      parse_msg("072  I --- 32:137527 63:262142 --:------ 10E0 038 "
                "000001C84F0E0A6AFEFFFFFFFFFF0B0C07E1564D442D303252505335340000"
                "00000000000000"));

  // 3. TRV
  discovery.on_message(
      parse_msg("080  I --- 04:089123 --:------ 01:145678 3150 002 0064"));

  const auto &devices = discovery.get_devices();
  TEST_ASSERT(devices.size() == 3, "Discovered 3 devices total");

  const auto &ctl = devices.at("01:145678");
  std::string ctl_yaml = discovery.generate_device_yaml(ctl);
  TEST_ASSERT(ctl_yaml.find("climate:") != std::string::npos,
              "Controller YAML contains climate platform");
  TEST_ASSERT(ctl_yaml.find("Living Room") != std::string::npos,
              "Controller YAML contains Living Room");
  TEST_ASSERT(ctl_yaml.find("device_id: ramses_01_145678") != std::string::npos,
              "Controller YAML contains device_id");
  TEST_ASSERT(ctl_yaml.find("fan:") == std::string::npos,
              "Controller YAML does NOT contain fan platform");

  const auto &hvac = devices.at("32:137527");
  std::string hvac_yaml = discovery.generate_device_yaml(hvac);
  TEST_ASSERT(hvac_yaml.find("fan:") != std::string::npos,
              "HVAC YAML contains fan platform");
  TEST_ASSERT(hvac_yaml.find("device_id: ramses_32_137527") !=
                  std::string::npos,
              "HVAC YAML contains device_id");
  TEST_ASSERT(hvac_yaml.find("scheme: hopper") != std::string::npos,
              "HVAC YAML specifies scheme: hopper");

  std::string json = discovery.generate_json(2000);
  TEST_ASSERT(!json.empty(), "JSON output is not empty");
  TEST_ASSERT(json.find("\"device_count\": 3") != std::string::npos,
              "JSON contains device_count: 3");
  TEST_ASSERT(json.find("\"address\": \"01:145678\"") != std::string::npos,
              "JSON contains controller address");
  TEST_ASSERT(json.find("\"type_label\": \"Evohome Controller\"") !=
                  std::string::npos,
              "JSON contains controller type label");
  TEST_ASSERT(json.find("\"name\": \"Living Room\"") != std::string::npos,
              "JSON contains Living Room zone name");
  TEST_ASSERT(json.find("\"temp\": 21.3") != std::string::npos,
              "JSON contains Living Room zone temp");
  TEST_ASSERT(json.find("\"address\": \"32:137527\"") != std::string::npos,
              "JSON contains MVHR address");
  TEST_ASSERT(json.find("\"full_yaml\":") != std::string::npos,
              "JSON contains full_yaml field");
  TEST_ASSERT(json.find("\"yaml\":") != std::string::npos,
              "JSON contains per-device yaml field");
  TEST_ASSERT(json.find("\"packets\": [") != std::string::npos,
              "JSON contains live traffic packets list");
  TEST_ASSERT(json.find("\"opcode\": \"10E0\"") != std::string::npos,
              "JSON contains 10E0 packet");
  TEST_ASSERT(json.find("\"opcode_name\": \"Device Info / Signature\"") !=
                  std::string::npos,
              "JSON contains decoded opcode name");
  TEST_ASSERT(json.find("\"entity_slots\":") != std::string::npos,
              "JSON contains entity_slots telemetry");
  TEST_ASSERT(json.find("\"dropped_entities\":") != std::string::npos,
              "JSON contains dropped_entities count");
  TEST_ASSERT(json.find("\"sensor\": {\"used\":") != std::string::npos,
              "JSON contains sensor slot stats");
}

void test_traffic_stream_and_foldout_decoding() {
  std::cout
      << "\n--- Testing Traffic Stream & Hopper D375 Fold-Out Decoding ---\n";
  RamsesDiscoveryComponent discovery;

  // Ingest Hopper D375 31DA telemetry packet
  discovery.on_message(parse_msg(
      "072  I --- 32:137527 63:262142 --:------ 31DA 030 "
      "00EE180800085C0000000000000000000000000000000000000000000000"));

  const auto &packets = discovery.get_recent_packets();
  TEST_ASSERT(!packets.empty(),
              "Packets list is populated in discovery engine");
  TEST_ASSERT(packets.front().opcode_hex == "31DA",
              "Latest packet opcode is 31DA");
  TEST_ASSERT(packets.front().opcode_name == "Ventilation Status & Telemetry",
              "Opcode name is Ventilation Status & Telemetry");

  bool has_supply_temp = false;
  for (const auto &f : packets.front().fields) {
    if (f.name == "Supply Temperature" &&
        f.value.find("°C") != std::string::npos) {
      has_supply_temp = true;
      break;
    }
  }
  TEST_ASSERT(has_supply_temp,
              "Decoded Supply Temperature field in fold-out breakdown");

  std::string json = discovery.generate_json(1000);
  TEST_ASSERT(json.find("\"packets\":") != std::string::npos,
              "JSON output contains packets array");
  TEST_ASSERT(json.find("Ventilation Status & Telemetry") != std::string::npos,
              "JSON contains Ventilation Status name");
  TEST_ASSERT(json.find("Supply Temperature") != std::string::npos,
              "JSON contains decoded field name");
}

void test_ufc_discovery_and_30c9() {
  std::cout
      << "\n--- Testing UFC (02:) Heat Classification & 30C9 Circuits ---\n";
  RamsesDiscoveryComponent discovery;

  // HCC100 frames from upstream ramses_rf de79447a (issue 1384)
  discovery.on_message(
      parse_msg("060  I --- 02:088037 --:------ 02:088037 30C9 018 "
                "E107B1E206FBE37FFFE47FFFE57FFFE67FFF"));
  discovery.on_message(
      parse_msg("060  I --- 02:088017 --:------ 02:088017 30C9 018 "
                "E107A9E20794E307A9E407B1E57FFFE67FFF"));
  discovery.on_message(parse_msg(
      "060  I --- 02:088017 --:------ 02:088017 3150 008 2106220A230824C6"));

  const auto &devices = discovery.get_devices();
  TEST_ASSERT(devices.count("02:088037") == 1, "Discovered UFC 02:088037");
  TEST_ASSERT(devices.count("02:088017") == 1, "Discovered UFC 02:088017");

  const auto &ufc_037 = devices.at("02:088037");
  TEST_ASSERT(ufc_037.device_type == "ufc", "02:088037 classified as ufc");
  TEST_ASSERT(!ufc_037.is_hvac, "02:088037 is NOT classified as hvac");
  TEST_ASSERT(ufc_037.zones.size() == 2,
              "02:088037 keeps 2 valid circuits (ignores 0x7FFF)");
  TEST_ASSERT(ufc_037.zones.count(0xE1) == 1 &&
                  std::abs(ufc_037.zones.at(0xE1).last_temp - 19.69f) < 0.01f,
              "02:088037 Circuit E1 temp is 19.69 C");
  TEST_ASSERT(ufc_037.zones.count(0xE2) == 1 &&
                  std::abs(ufc_037.zones.at(0xE2).last_temp - 17.87f) < 0.01f,
              "02:088037 Circuit E2 temp is 17.87 C");

  const auto &ufc_017 = devices.at("02:088017");
  TEST_ASSERT(ufc_017.device_type == "ufc", "02:088017 classified as ufc");
  TEST_ASSERT(ufc_017.zones.size() == 4,
              "02:088017 keeps 4 valid circuits (E1-E4)");
  TEST_ASSERT(ufc_017.last_telemetry.count("heat_demand") == 1 &&
                  std::abs(ufc_017.last_telemetry.at("heat_demand") - 99.0f) <
                      0.1f,
              "02:088017 3150 max heat_demand is 99.0%");

  std::string dev_yaml = discovery.generate_device_yaml(ufc_017);
  TEST_ASSERT(dev_yaml.find("type: zone_temperature") != std::string::npos,
              "UFC device YAML emits zone_temperature");
  TEST_ASSERT(dev_yaml.find("zone_index: 225") != std::string::npos,
              "UFC device YAML emits zone_index: 225 (0xE1)");
  TEST_ASSERT(dev_yaml.find("type: heat_demand") != std::string::npos,
              "UFC device YAML emits heat_demand");
  TEST_ASSERT(dev_yaml.find("fan:") == std::string::npos,
              "UFC device YAML does NOT emit fan platform");

  std::string full_yaml = discovery.generate_yaml();
  TEST_ASSERT(full_yaml.find("zone_index: 225") != std::string::npos,
              "Full YAML contains UFC circuit zone_index: 225");
  TEST_ASSERT(full_yaml.find("fan:") == std::string::npos,
              "Full YAML does NOT emit fan platform for UFCs");

  std::string json = discovery.generate_json(1000);
  TEST_ASSERT(json.find("\"device_type\": \"ufc\"") != std::string::npos,
              "JSON reports device_type: ufc");
  TEST_ASSERT(json.find("\"type_label\": \"UFH Controller (HCE80/HCC100)\"") !=
                  std::string::npos,
              "JSON reports UFH Controller type_label");
}

void test_controller_zone_bounds_and_sentinels() {
  std::cout << "\n--- Testing Controller Zone Bounds & 0x7FFF Sentinels ---\n";
  RamsesDiscoveryComponent discovery;

  // 30C9: Zone 0 valid (21.20 C), Zone 1 invalid (0x7FFF), FA & E1 out of
  // range
  discovery.on_message(
      parse_msg("045  I --- 01:145678 --:------ 01:145678 30C9 012 "
                "000848017FFFFA0848E10848"));
  // 2309: Zone 2 valid (20.00 C), Zone 3 invalid (0x7FFF), FC out of range
  discovery.on_message(parse_msg(
      "045  I --- 01:145678 --:------ 01:145678 2309 009 0207D0037FFFFC07D0"));
  // 0004: Domain FA ("DHW") must not create a zone
  discovery.on_message(
      parse_msg("045 RP --- 01:145678 18:005612 --:------ 0004 022 "
                "FA004448570000000000000000000000000000000000"));

  const auto &ctl = discovery.get_devices().at("01:145678");
  TEST_ASSERT(ctl.zones.size() == 2,
              "Controller keeps only valid zones 0 and 2");
  TEST_ASSERT(ctl.zones.count(0) == 1 && ctl.zones.at(0).has_temp,
              "Zone 0 has valid temperature");
  TEST_ASSERT(ctl.zones.count(2) == 1 && ctl.zones.at(2).has_setpoint,
              "Zone 2 has valid setpoint");
  TEST_ASSERT(ctl.zones.count(1) == 0, "Zone 1 (0x7FFF temp) ignored");
  TEST_ASSERT(ctl.zones.count(3) == 0, "Zone 3 (0x7FFF setpoint) ignored");
  TEST_ASSERT(ctl.zones.count(0xE1) == 0, "Circuit 0xE1 ignored on CTL");
  TEST_ASSERT(ctl.zones.count(0xFA) == 0, "Domain 0xFA ignored on CTL");
  TEST_ASSERT(ctl.zones.count(0xFC) == 0, "Domain 0xFC ignored on CTL");
}

void test_quiet_co2_sensor_reclassification() {
  std::cout << "\n--- Testing Quiet 32: CO2 Sensor Reclassification ---\n";
  RamsesDiscoveryComponent discovery;

  // 1. Standalone quiet 32: CO2 sensor broadcasting 3x I 1298 (600 ppm)
  for (int i = 0; i < 3; ++i) {
    discovery.on_message(
        parse_msg("045  I --- 32:090174 --:------ 32:090174 1298 003 000258"));
  }
  const auto &co2_dev = discovery.get_devices().at("32:090174");
  TEST_ASSERT(co2_dev.device_type == "sensor",
              "Quiet 32: CO2 sensor reclassified from hvac to sensor");
  TEST_ASSERT(!co2_dev.is_hvac, "Quiet 32: CO2 sensor has is_hvac == false");
  TEST_ASSERT(co2_dev.last_telemetry.count("co2") == 1 &&
                  std::abs(co2_dev.last_telemetry.at("co2") - 600.0f) < 0.1f,
              "Quiet 32: CO2 telemetry is 600 ppm");

  std::string co2_yaml = discovery.generate_device_yaml(co2_dev);
  TEST_ASSERT(co2_yaml.find("type: co2") != std::string::npos,
              "CO2 sensor YAML emits type: co2");
  TEST_ASSERT(co2_yaml.find("fan:") == std::string::npos,
              "CO2 sensor YAML does NOT emit fan platform");

  // 4th I 1298 (800 ppm) continues updating telemetry via process_sensor_packet
  discovery.on_message(
      parse_msg("045  I --- 32:090174 --:------ 32:090174 1298 003 000320"));
  TEST_ASSERT(std::abs(co2_dev.last_telemetry.at("co2") - 800.0f) < 0.1f,
              "Reclassified 32: CO2 sensor updates to 800 ppm");

  // 2. Gateway RQ 2411 probe does NOT prevent quiet CO2 reclassification
  discovery.on_message(
      parse_msg("045 RQ --- 18:000001 32:090175 --:------ 2411 001 00"));
  for (int i = 0; i < 3; ++i) {
    discovery.on_message(
        parse_msg("045  I --- 32:090175 --:------ 32:090175 1298 003 000258"));
  }
  const auto &probed_co2 = discovery.get_devices().at("32:090175");
  TEST_ASSERT(probed_co2.device_type == "sensor" && !probed_co2.is_hvac,
              "Gateway RQ 2411 does not block 32: CO2 reclassification");

  // 3. Integrated-CO2 fan emitting I 31DA + 3x I 1298 stays hvac
  discovery.on_message(parse_msg(
      "072  I --- 32:150000 63:262142 --:------ 31DA 030 "
      "00EE180800085C0000000000000000000000000000000000000000000000"));
  for (int i = 0; i < 3; ++i) {
    discovery.on_message(
        parse_msg("045  I --- 32:150000 --:------ 32:150000 1298 003 000258"));
  }
  const auto &int_fan = discovery.get_devices().at("32:150000");
  TEST_ASSERT(int_fan.device_type == "hvac" && int_fan.is_hvac,
              "Fan with I 31DA + I 1298 stays hvac");

  // 4. Fan receiving RQ 2411 from a bound remote stays hvac
  discovery.on_message(
      parse_msg("045 RQ --- 37:169161 32:150001 --:------ 2411 001 00"));
  for (int i = 0; i < 3; ++i) {
    discovery.on_message(
        parse_msg("045  I --- 32:150001 --:------ 32:150001 1298 003 000258"));
  }
  const auto &rem_fan = discovery.get_devices().at("32:150001");
  TEST_ASSERT(rem_fan.device_type == "hvac" && rem_fan.is_hvac,
              "Fan receiving remote RQ 2411 stays hvac");

  // 5. Reclassified 32:090174 that later emits I 31DA promotes back to hvac
  discovery.on_message(parse_msg(
      "072  I --- 32:090174 63:262142 --:------ 31DA 030 "
      "00EE180800085C0000000000000000000000000000000000000000000000"));
  TEST_ASSERT(co2_dev.device_type == "hvac" && co2_dev.is_hvac,
              "Later I 31DA promotes reclassified device back to hvac");
}

void test_poller_integration_and_reclassification() {
  std::cout << "\n--- Testing Discovery <-> RamsesPoller Synchronization ---\n";
  RamsesDiscoveryComponent discovery;
  RamsesPoller poller;
  poller.set_enabled(true);
  discovery.set_poller(&poller);

  // 1. Controller + zone 0
  discovery.on_message(
      parse_msg("064  I --- 01:145678 --:------ 01:145678 30C9 003 000850"));
  // 2. OTB
  discovery.on_message(
      parse_msg("045  I --- 10:048122 --:------ 10:048122 3EF0 003 003200"));
  // 3. UFC
  discovery.on_message(
      parse_msg("060  I --- 02:088037 --:------ 02:088037 30C9 006 E107B1"));
  // 4. Battery TRV (must produce 0 tasks)
  discovery.on_message(
      parse_msg("080  I --- 04:089123 --:------ 01:145678 3150 002 0064"));

  auto count_tasks_for = [&](const std::string &addr_str, uint16_t opcode = 0) {
    RamsesAddress addr = RamsesAddress::from_string(addr_str);
    size_t count = 0;
    for (const auto &[k, t] : poller.get_tasks()) {
      if (k.device_addr == addr && (opcode == 0 || k.opcode == opcode))
        count++;
    }
    return count;
  };

  // CTL has 5 device tasks (10E0, 1F41, 2E04, 313F, 1100) + 4 zone 0 tasks
  TEST_ASSERT(count_tasks_for("01:145678") == 9,
              "CTL 01:145678 registered 9 poller tasks");
  // OTB has 10E0 + 3EF0 + 12 OpenTherm Data-IDs = 14
  TEST_ASSERT(count_tasks_for("10:048122") == 14,
              "OTB 10:048122 registered 14 poller tasks");
  // UFC has 10E0 + 1F09 = 2
  TEST_ASSERT(count_tasks_for("02:088037") == 2,
              "UFC 02:088037 registered 2 poller tasks");
  // TRV has 0
  TEST_ASSERT(count_tasks_for("04:089123") == 0,
              "Battery TRV 04:089123 has 0 poller tasks");

  // 5. Quiet 32: CO2 sensor starts as FAN (10E0 + 10D0), then reclassifies
  //    to sensor/CO2 after 3x I 1298 (dropping 10D0 and reverting 10E0 to
  //    daily)
  RamsesAddress co2_addr = RamsesAddress::from_string("32:090174");
  discovery.on_message(
      parse_msg("045  I --- 32:090174 --:------ 32:090174 1298 003 000258"));
  TEST_ASSERT(count_tasks_for("32:090174") == 2 &&
                  count_tasks_for("32:090174", 0x10D0) == 1,
              "Initial 32:090174 schedules FAN tasks (10E0 + 10D0)");

  discovery.on_message(
      parse_msg("045  I --- 32:090174 --:------ 32:090174 1298 003 000258"));
  discovery.on_message(
      parse_msg("045  I --- 32:090174 --:------ 32:090174 1298 003 000258"));
  TEST_ASSERT(count_tasks_for("32:090174") == 1 &&
                  count_tasks_for("32:090174", 0x10D0) == 0,
              "Reclassified 32:090174 prunes 10D0 and keeps only 10E0");
  auto t_it =
      poller.get_tasks().find(PollingTaskKey{co2_addr, 0x10E0, false, 0});
  TEST_ASSERT(t_it != poller.get_tasks().end() &&
                  t_it->second.interval_s == POLL_INTERVAL_DAILY_S,
              "Reclassified 32:090174 reverts 10E0 to daily interval");

  // 6. Passive discovery (active_probing = false) registers 0 poller tasks
  RamsesDiscoveryComponent passive_disc;
  RamsesPoller passive_poller;
  passive_poller.set_enabled(true);
  passive_disc.set_active_probing(false);
  passive_disc.set_poller(&passive_poller);
  passive_disc.on_message(
      parse_msg("045  I --- 10:048122 --:------ 10:048122 3EF0 003 003200"));
  TEST_ASSERT(passive_poller.get_tasks().empty(),
              "Passive discovery (active_probing=false) adds 0 poller tasks");
}

int main() {
  std::cout << "========================================\n";
  std::cout << "Running Ramses Discovery Platform Unit Tests\n";
  std::cout << "========================================\n";

  test_passive_discovery();
  test_yaml_generation();
  test_real_world_system_logs();
  test_real_world_opentherm_log();
  test_hopper_d375_discovery();
  test_json_generation_and_device_yaml();
  test_traffic_stream_and_foldout_decoding();
  test_ufc_discovery_and_30c9();
  test_controller_zone_bounds_and_sentinels();
  test_quiet_co2_sensor_reclassification();
  test_poller_integration_and_reclassification();

  std::cout << "\n========================================\n";
  std::cout << "Results: " << tests_passed << "/" << tests_run
            << " tests passed.\n";
  std::cout << "========================================\n";

  return (tests_passed == tests_run) ? 0 : 1;
}
