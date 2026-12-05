# RAMSES ESP Testing & Parity Framework

This directory contains the automated test suite, mock hardware simulators, and dual-sided parity verification harness for `esphome-ramses`.

---

## 1. Why We Test This Way

The Honeywell RAMSES II protocol and multi-vendor MVHR ecosystem (Orcon, Itho, Vasco, Zehnder) have been reverse-engineered over many years in Python by the `ramses_rf` / `ramses_cc` community. 

When porting this functionality to high-performance, zero-heap C++ in ESPHome, we face two critical testing challenges:
1. **Physical RF Hardware Constraints**: We cannot rely on having physical Evohome controllers, TRVs, or MVHR units connected to CI runners.
2. **Behavioral Divergence Risk**: Subtle protocol edge cases (sentinel error values like `0x7FFF`, multi-zone array packing, fixed-point scalings, OEM byte signatures) could silently break if our C++ decoders disagree with standard `ramses_rf` decoding.

To solve both challenges, we use a **Dual-Sided Parity Testing Architecture**:

```
                         ┌────────────────────────────────────┐
                         │   Canonical Test Fixtures (JSON)   │
                         │   `tests/fixtures/parity_cases.json`│
                         └─────────────────┬──────────────────┘
                                           │ Input Packet (HGI80) & Expected Values
                  ┌────────────────────────┴────────────────────────┐
                  │                                                 │
                  ▼                                                 ▼
     ┌─────────────────────────┐                       ┌─────────────────────────┐
     │    C++ Decoder Suite    │                       │    Python ramses_rf     │
     │  `test_parity_cases`    │                       │  `test_parity_harness`  │
     └────────────┬────────────┘                       └────────────┬────────────┘
                  │ Decoded C++ Values                              │ Decoded Python Values
                  │                                                 │
                  └────────────────────────┬────────────────────────┘
                                           │
                                           ▼
                         ┌────────────────────────────────────┐
                         │   Assert 100% Differential Parity  │
                         └────────────────────────────────────┘
```

---

## 2. Directory Structure

* **`fixtures/parity_cases.json`**:  
  The single source of truth containing canonical test cases across all supported opcodes (`1F09`, `2309`, `30C9`, `0004`, `22F1`, `10E0`, `3150`, `1060`, `3220`, `10D0`). It specifies the raw HGI80 packet and the exact expected decoded fields.
* **`mock/mock_ramses_esp.h` / `mock_ramses_esp.cpp`**:  
  Universal simulation engine containing configurable virtual devices:
  * `MockEvohomeController`: Simulates multi-zone heating controllers with ASCII zone name queries (`RQ 0004`), structure queries (`RQ 0005`), setpoint queries (`RQ 2309`), and setpoint/mode writes (`W 2309`, `W 1F09`).
  * `MockMvhrVentilator`: Simulates MVHR units with configurable vendor profiles (Orcon, Itho, Vasco, Zehnder), OEM signatures (`RQ 10E0`), and fan speed commands (`W 22F1`).
  * `MockTrv`: Simulates radiator valves broadcasting heat demand (`0x3150`) and battery telemetry (`0x1060`).
  * `MockOpenThermBridge`: Simulates boiler bridges broadcasting modulation and status (`0x3220`).
* **`test_protocol.cpp`**:  
  Low-level unit tests for Manchester codecs, address parsing/formatting, and HGI80 framing.
* **`test_mock.cpp`**:  
  Integration tests verifying virtual device simulation and bidirectional query/reply flows.
* **`test_parity_cases.cpp`**:  
  C++ test runner that validates the parity fixture structure, parses each HGI80 frame, and verifies the currently covered semantic fields.
* **`test_parser_corpus.cpp`**:  
  Bulk corpus regression test runner that recursively ingests the local corpus of **170 `packet.log` files**. It reports candidate frames, invalid packets, per-opcode coverage, and known-opcode decode failures; supported inbound payloads must decode successfully.
* **`test_payload_structure.cpp`**:
  Native minimum-length contract test covering every supported payload decoder.
* **`test_devices_sensors.cpp`**:  
  Integration tests for sensor and binary sensor types, including relay-index filtering and HVAC diagnostics such as bypass position/activity and filter lifetime.
* **`test_devices_climate.cpp`**:  
  Unit tests for multi-zone heating climate entities, target setpoint overrides, and mode synchronizations.
* **`test_devices_fan.cpp`**:  
  Unit tests for ventilation / fan platform across OEM schemes (Orcon, Vasco, Itho, Zehnder).
* **`test_devices_water_heater.cpp`**:  
  Unit tests for Domestic Hot Water (DHW) cylinder temperatures, setpoints, and operating states.

---

## 3. How to Run the Tests

### C++ Native Unit Tests & Corpus Regression (Instant Native Execution)
```bash
mkdir -p tests/build && cd tests/build
cmake ..
make -j4
ctest --output-on-failure
```

### Full Python & C++ Parity Harness
```bash
uv run python tests/test_parity_harness.py
```

The Python half requires the `ramses_rf`/`ramses_tx` dependencies to be installed in
the active environment. The native C++ parity target can be run independently with
`ctest --test-dir tests/build -R ParityJsonTest`.

### Regression Corpus Parity Subset
```bash
uv run python tests/test_parity_corpus.py
```

Run the native semantic bridge over the subset with:

```bash
uv run python tests/test_parity_corpus_native.py
```

### ESPHome Example Validation
```bash
python3 tests/validate_examples.py
```

This validates the base gateway, static device, and separate discovery examples
with `esphome config`. It checks the generated YAML contract without compiling
firmware or moving discovery behavior into `ramses_devices`.

This deterministically selects one inbound packet for each supported opcode and
payload-length variant from `ramses_rf/tests/fixtures/regression_packets_sorted.txt`.
The accompanying regression test also streams every structurally valid supported
inbound frame from the full 32,325-line fixture through `ramses_rf`.
Generate the JSON selection for inspection or future native differential tests with:

```bash
uv run python tests/extract_parity_corpus.py --output /tmp/parity_corpus.json
```

### C. Adding a New Test Case
To add coverage for a new opcode or vendor quirk:
1. Open `tests/fixtures/parity_cases.json`.
2. Add an entry with the test case name, description, raw HGI80 line, and expected decoded fields.
3. Run `python3 tests/test_parity_harness.py` to verify that both `ramses_rf` and the C++ decoders pass.

## Climate current temperature capability

`DevicesClimateTest` verifies the declared current-temperature feature as well as
real four-zone 30C9 data, individual RP routing, publication counts, initial NAN,
7FFF/7EFF sentinel handling, zero/negative measurements, HR92 address filtering,
2309 setpoints and 2E04 mode. The capability assertion was run against the original
implementation and failed before the one-line traits fix. The climate stub models
feature flags and counts publish_state calls; this is not a test of ESPHome API
serialization, transport, or Home Assistant rendering.

The production API is verified against ESPHome 2026.11.1:
- [ClimateTraits::add_feature_flags](https://raw.githubusercontent.com/esphome/esphome/2026.11.1/esphome/components/climate/climate_traits.h)
- [API current-temperature feature gate](https://raw.githubusercontent.com/esphome/esphome/2026.11.1/esphome/components/api/api_connection.cpp)

The project documentation does not promise a pre-feature-flags ESPHome version;
CI installs current ESPHome without a legacy version matrix. This fix uses the
modern feature-flags API directly. Releases predating that API require the older
set_supports_current_temperature setter and are not covered by this compatibility
claim. ESP-IDF 5.5.6 does not affect the traits API; no radio code is changed.
