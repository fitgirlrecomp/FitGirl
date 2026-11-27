#!/usr/bin/env python3
"""Compare the invariant Vulkan properties of two E3a preview records."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

from phase0.load import RecordError, load_record


SCHEMA = "phase0.e3a.preview.v1"


def invariants(path: Path) -> dict:
    record = load_record(path)
    if record["schema"] != SCHEMA:
        raise RecordError(f"{path}: expected schema {SCHEMA}")
    vulkan = record["vulkan"]
    devices = {}
    for device in vulkan["devices"]:
        key = (device["device_uuid"], device["driver_uuid"])
        if key in devices:
            raise RecordError(f"{path}: duplicate device and driver UUID pair {key}")
        stable = {
            field: value
            for field, value in device.items()
            if field not in {"index", "memory", "time_domains"}
        }
        memory = device["memory"]
        stable["memory"] = {
            "budget_supported": memory["budget_supported"],
            "types": memory["types"],
            "heaps": [
                {field: heap[field] for field in ("index", "size_bytes", "flags")}
                for heap in memory["heaps"]
            ],
        }
        times = device["time_domains"]
        stable["time_domains"] = {
            **times,
            "domains": sorted(times["domains"], key=lambda domain: domain["raw"]),
        }
        devices[key] = stable
    if not devices:
        raise RecordError(f"{path}: no devices to compare")
    return {
        "header_version": vulkan["header_version"],
        "loader_version": vulkan["loader_version"],
        "instance_version": vulkan["instance_version"],
        "devices": {"/".join(key): value for key, value in devices.items()},
    }


def differences(left: object, right: object, field: str = "vulkan") -> list[dict]:
    if isinstance(left, dict) and isinstance(right, dict):
        changes = []
        for key in sorted(left.keys() | right.keys()):
            child = f"{field}.{key}"
            if key not in left:
                changes.append({"field": child, "added": right[key]})
            elif key not in right:
                changes.append({"field": child, "removed": left[key]})
            else:
                changes.extend(differences(left[key], right[key], child))
        return changes
    if left != right:
        return [{"field": field, "first": left, "second": right}]
    return []


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("first", type=Path)
    parser.add_argument("second", type=Path)
    args = parser.parse_args()
    try:
        first = invariants(args.first)
        second = invariants(args.second)
    except (RecordError, OSError, ValueError, KeyError, TypeError, AttributeError) as error:
        print(f"compare_vkmem: {error}", file=sys.stderr)
        return 2
    changes = differences(first, second)
    print(json.dumps({"identical": not changes, "differences": changes}, indent=2))
    return 1 if changes else 0


if __name__ == "__main__":
    sys.exit(main())
