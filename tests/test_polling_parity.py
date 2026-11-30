#!/usr/bin/env python3
"""Dual-Sided Active Polling Parity Test.

Compares every active polling schedule, startup delay, retry cadence,
OpenTherm parity-encoded Data-ID payload, and generated RQ HGI80 wire frame
produced by C++ RamsesPoller against upstream ramses_rf (PollingManager,
DEFAULT_POLLING_SCHEDULES, OPENTHERM_POLL_DATA_IDS, encode_opentherm_payload,
build_rq_cmd, and ramses_tx.packet.Packet.from_port).
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
from datetime import UTC
from datetime import datetime as dt
from types import SimpleNamespace

from ramses_rf.const import Code, DevType
from ramses_rf.devices.helpers import build_rq_cmd
from ramses_rf.messages import Message
from ramses_rf.pipeline.polling import (
    INTERVAL_STARTUP_2E04,
    INTERVAL_STARTUP_POLL,
    PollingManager,
)
from ramses_rf.protocol.opentherm import encode_opentherm_payload
from ramses_tx.packet import Packet


def _find_test_poller_binary(script_dir: str) -> str:
    repo_root = os.path.dirname(script_dir)
    candidates = (
        os.path.join(script_dir, "build", "test_poller"),
        os.path.join(repo_root, "build", "test_poller"),
    )
    for path in candidates:
        if os.path.exists(path):
            return path
    raise FileNotFoundError(
        f"test_poller binary not found in {candidates}; build CMake tests first."
    )


def _make_mock_device(
    device_id: str,
    slug: str,
    *,
    is_battery: bool = False,
    is_faked: bool = False,
    supports_10d0: bool = False,
    zones: list[tuple[str, bool]] | None = None,
) -> SimpleNamespace:
    tcs = None
    if zones is not None:
        zone_objs = [
            SimpleNamespace(index=zi, sensor=("03:000001" if has_sensor else None))
            for zi, has_sensor in zones
        ]
        tcs = SimpleNamespace(
            zones=zone_objs,
            zone_by_index={z.index: z for z in zone_objs},
        )
    return SimpleNamespace(
        id=device_id,
        _SLUG=slug,
        is_battery=is_battery,
        is_faked=is_faked,
        supports_10d0=supports_10d0,
        polling_interval=None,
        _polling_interval_scalar=None,
        tcs=tcs,
    )


def _python_tasks_for_device(
    dev: SimpleNamespace,
) -> dict[tuple[str, str, str | None], dict]:
    gateway = SimpleNamespace(config=SimpleNamespace(disable_polling=False))
    mgr = PollingManager(gateway)
    t_before = dt.now(UTC)
    mgr.update_device_tasks(dev)

    result: dict[tuple[str, str, str | None], dict] = {}
    for key, task in mgr._tasks.items():
        dev_id = key[0]
        code = str(key[1])
        subkey = key[2] if len(key) > 2 else None
        payload = task.payload or "00"
        dto = build_rq_cmd(dev_id, code, payload=payload)
        approx_delay = round((task.next_due - t_before).total_seconds())
        expected_delay = (
            INTERVAL_STARTUP_2E04
            if code == str(Code._2E04)
            else min(task.interval, INTERVAL_STARTUP_POLL)
        )
        assert abs(approx_delay - expected_delay) <= 2

        result[(dev_id, code, subkey)] = {
            "device_id": dev_id,
            "opcode": code,
            "subkey": subkey,
            "interval_s": task.interval,
            "startup_delay_s": expected_delay,
            "retry_interval_s": task.retry_interval or 0,
            "payload_hex": payload,
            "dto_str": str(dto),
        }
    return result


def main() -> int:
    script_dir = os.path.dirname(os.path.abspath(__file__))
    poller_bin = _find_test_poller_binary(script_dir)

    res = subprocess.run(
        [poller_bin, "--dump-parity"],
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode != 0:
        print(res.stderr)
        raise RuntimeError(f"test_poller --dump-parity failed ({res.returncode})")

    cpp_data = json.loads(res.stdout)

    # 1. Verify OpenTherm Data-ID 0x00 refusal & exact 255-ID parity
    assert cpp_data["opentherm_refused_id_00"] is True, (
        "C++ must refuse OpenTherm Data-ID 0x00"
    )
    ot_payloads: dict[str, str] = cpp_data["opentherm_payloads"]
    assert len(ot_payloads) == 255
    for data_id in range(1, 256):
        key = f"{data_id:02X}"
        py_hex = encode_opentherm_payload(data_id)
        cpp_hex = ot_payloads[key]
        assert cpp_hex == py_hex, (
            f"OpenTherm Data-ID 0x{key} mismatch: C++={cpp_hex} vs Python={py_hex}"
        )
    print(
        "[PASS] OpenTherm Data-ID 0x00 refusal and 255/255 parity-bit encodings match ramses_rf."
    )

    # 2. Verify every device class schedule & wire RQ frame against ramses_rf
    device_specs = {
        "CTL": _make_mock_device(
            "01:145038",
            DevType.CTL,
            zones=[("00", False), ("01", True)],
        ),
        "OTB": _make_mock_device("10:048122", DevType.OTB),
        "UFC": _make_mock_device("02:088037", DevType.UFC),
        "BDR": _make_mock_device("13:123456", DevType.BDR),
        "FAN_initial": _make_mock_device("32:155617", DevType.FAN, supports_10d0=False),
        "FAN_supports_10d0": _make_mock_device(
            "32:155617", DevType.FAN, supports_10d0=True
        ),
        "CO2": _make_mock_device("32:090174", DevType.CO2),
        "TRV": _make_mock_device("04:089123", DevType.TRV, is_battery=True),
        "THM": _make_mock_device("22:012345", DevType.THM, is_battery=True),
        "DHW": _make_mock_device("07:012345", DevType.DHW, is_battery=True),
        "REM": _make_mock_device("37:140340", DevType.REM, is_battery=True),
        "HGI": _make_mock_device("18:000730", DevType.HGI),
    }

    total_frames = 0
    for label, dev in device_specs.items():
        py_tasks = _python_tasks_for_device(dev)
        cpp_list = cpp_data["schedules"][label]
        cpp_tasks = {(t["device_id"], t["opcode"], t["subkey"]): t for t in cpp_list}
        assert len(cpp_tasks) == len(cpp_list), f"Duplicate C++ tasks in {label}"
        assert set(cpp_tasks.keys()) == set(py_tasks.keys()), (
            f"Task key set mismatch for {label}:\n"
            f"  C++-only: {set(cpp_tasks) - set(py_tasks)}\n"
            f"  Py-only:  {set(py_tasks) - set(cpp_tasks)}"
        )

        for k, py_t in py_tasks.items():
            cpp_t = cpp_tasks[k]
            assert cpp_t["interval_s"] == py_t["interval_s"], (
                f"{label} {k} interval mismatch: C++={cpp_t['interval_s']} vs Py={py_t['interval_s']}"
            )
            assert cpp_t["startup_delay_s"] == py_t["startup_delay_s"], (
                f"{label} {k} startup_delay mismatch: C++={cpp_t['startup_delay_s']} vs Py={py_t['startup_delay_s']}"
            )
            assert cpp_t["retry_interval_s"] == py_t["retry_interval_s"], (
                f"{label} {k} retry_interval mismatch: C++={cpp_t['retry_interval_s']} vs Py={py_t['retry_interval_s']}"
            )
            assert cpp_t["payload_hex"] == py_t["payload_hex"], (
                f"{label} {k} payload mismatch: C++={cpp_t['payload_hex']} vs Py={py_t['payload_hex']}"
            )

            # Strip leading RSSI prefix ("--- ") from RamsesMessage::to_hgi80()
            cpp_hgi80 = cpp_t["hgi80"]
            assert cpp_hgi80.startswith("--- "), f"Unexpected HGI80 prefix: {cpp_hgi80}"
            assert cpp_hgi80[4:] == py_t["dto_str"], (
                f"{label} {k} wire frame mismatch:\n  C++: {cpp_hgi80[4:]}\n  Py:  {py_t['dto_str']}"
            )

            # Verify ramses_tx + ramses_rf can parse every C++-generated RQ frame
            pkt = Packet.from_port(dt.now(UTC), cpp_hgi80)
            msg = Message(pkt.to_dto() if hasattr(pkt, "to_dto") else pkt)
            assert str(msg.verb).strip() == "RQ"
            assert str(msg.src.id) == "18:000730"
            assert str(msg.dst.id) == py_t["device_id"]
            assert f"{int(msg.code, 16):04X}" == py_t["opcode"]
            total_frames += 1

        print(f"[PASS] {label:18s}: {len(py_tasks):2d} tasks match ramses_rf exactly")

    print(
        f"\nALL ACTIVE POLLING PARITY CHECKS PASSED ({total_frames} wire frames + 255 OpenTherm IDs verified)!"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
