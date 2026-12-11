#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
#
# This file is part of openmediavault-md-rescue.
"""Assemble safe inactive RAID 1 arrays before local filesystems are mounted.

The script is intentionally conservative:

* It only touches arrays that are currently *inactive*.
* It only assembles RAID 1 (mirror) arrays.
* It requires at least ``raid_devices - 1`` members to be present, so a
  two-disk mirror with one disk connected is assembled, but an array with
  multiple missing members is left for manual recovery.
* It never mounts or modifies filesystems. systemd's normal local-fs
  handling takes over after the service completes.

Failures are logged and do not block the boot.
"""

from __future__ import annotations

import argparse
import os
import re
import stat
import subprocess
import sys
from typing import Any, Callable, Dict, List, Optional

try:
    import syslog
except ImportError:  # Windows test hosts do not provide syslog.
    syslog = None  # type: ignore[assignment]

DEFAULT_MDSTAT = "/proc/mdstat"
LOG_TAG = "omv-md-rescue"


def parse_mdstat(text: str) -> List[Dict[str, Any]]:
    """Parse the relevant fields from /proc/mdstat."""

    arrays: List[Dict[str, Any]] = []
    current: Optional[Dict[str, Any]] = None

    for line in text.splitlines():
        match = re.match(r"^(md\d+)\s*:\s*(.*)$", line)
        if match:
            if current is not None:
                arrays.append(current)
            rest = match.group(2)
            current = {
                "name": match.group(1),
                "devicefile": "/dev/" + match.group(1),
                "active": bool(re.search(r"\bactive\b", rest)),
                "inactive": bool(re.search(r"\binactive\b", rest)),
                "level": None,
                "raid_devices": None,
                "active_devices": None,
                "members": [],
                "syncaction": "idle",
                "syncprogress": None,
                "syncspeed": None,
                "synceta": None,
            }
            level = re.search(
                r"\b(raid\d+|linear|multipath|faulty|container)\b", rest
            )
            if level:
                current["level"] = level.group(1)
            counts = re.search(r"\[(\d+)/(\d+)\]", rest)
            if counts:
                current["raid_devices"] = int(counts.group(1))
                current["active_devices"] = int(counts.group(2))
            for member in re.finditer(
                r"([A-Za-z0-9._-]+)\[(\d+)\](?:\(([FSR])\))?", rest
            ):
                flag = member.group(3)
                state = {"F": "faulty", "S": "spare", "R": "replacement"}.get(
                    flag, "active"
                )
                current["members"].append(
                    {
                        "devicefile": "/dev/" + member.group(1),
                        "slot": int(member.group(2)),
                        "state": state,
                    }
                )
            continue

        if current is None:
            continue

        counts = re.search(r"\[(\d+)/(\d+)\]", line)
        if counts:
            if current["raid_devices"] is None:
                current["raid_devices"] = int(counts.group(1))
            if current["active_devices"] is None:
                current["active_devices"] = int(counts.group(2))

        sync = re.search(
            r"\b(resync|recovery|reshape|check|repair)\s*=\s*([0-9.]+)%",
            line,
            re.IGNORECASE,
        )
        if sync:
            current["syncaction"] = sync.group(1).lower()
            current["syncprogress"] = float(sync.group(2))
        speed = re.search(r"\bspeed=([^\s]+)", line)
        if speed:
            current["syncspeed"] = speed.group(1)
        eta = re.search(r"\bfinish=([^\s]+)", line)
        if eta:
            current["synceta"] = eta.group(1)

    if current is not None:
        arrays.append(current)
    return arrays


def examine_member(devicefile: str) -> Optional[Dict[str, Any]]:
    """Return selected mdadm --examine fields for a member device."""

    try:
        result = subprocess.run(
            ["mdadm", "--examine", devicefile],
            capture_output=True,
            text=True,
            check=False,
            timeout=30,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    if result.returncode != 0:
        return None
    data: Dict[str, Any] = {"members": []}
    for line in result.stdout.splitlines():
        match = re.match(r"^\s*([^:]+?)\s*:\s*(.*)$", line)
        if not match:
            continue
        key = match.group(1).strip()
        value = match.group(2).strip()
        if key == "Level":
            data["level"] = value.lower()
        elif key == "Raid Devices":
            try:
                data["raid_devices"] = int(value)
            except ValueError:
                pass
        elif key == "Total Devices":
            try:
                data["total_devices"] = int(value)
            except ValueError:
                pass
        elif key == "Array UUID":
            data["uuid"] = value
        elif key == "Name":
            data["name"] = value
        elif key == "State":
            data["state"] = value.lower()
    return data


def is_block_device(path: str) -> bool:
    try:
        return stat.S_ISBLK(os.stat(path).st_mode)
    except OSError:
        return False


def required_members(raid_devices: int) -> int:
    """Members required for an automatic mirrored-array assembly.

    A two-disk RAID 1 needs one member. Larger mirrors require all but one
    member so a single stale disk cannot silently become the array source.
    """

    if raid_devices <= 1:
        return 1
    return max(1, raid_devices - 1)


def assess_array(
    array: Dict[str, Any],
    examine: Callable[[str], Optional[Dict[str, Any]]] = examine_member,
) -> Optional[Dict[str, Any]]:
    """Return recovery information if the inactive array is safe to assemble."""

    if not array.get("inactive"):
        return None
    members = [
        member["devicefile"]
        for member in array.get("members", [])
        if is_block_device(member["devicefile"])
    ]
    if not members:
        return None
    # Prefer a member that actually has mdadm metadata.
    info: Optional[Dict[str, Any]] = None
    for member in members:
        info = examine(member)
        if info:
            break
    if not info:
        return None
    if str(info.get("level", "")).lower() not in ("raid1", "mirror"):
        return None
    try:
        raid_devices = int(info.get("raid_devices", 0))
    except (TypeError, ValueError):
        raid_devices = 0
    if raid_devices < 2:
        return None
    if len(members) < required_members(raid_devices):
        return None
    return {
        "devicefile": array["devicefile"],
        "level": info.get("level", "raid1"),
        "raid_devices": raid_devices,
        "members": members,
        "uuid": info.get("uuid"),
    }


def log(message: str) -> None:
    print(message)
    if syslog is None:
        return
    try:
        syslog.syslog(syslog.LOG_INFO, message)
    except OSError:
        pass


def assemble_array(devicefile: str, members: List[str], dry_run: bool = False) -> bool:
    if dry_run:
        log("dry-run: would assemble %s from %s" % (devicefile, " ".join(members)))
        return True
    try:
        subprocess.run(
            ["mdadm", "--stop", devicefile],
            capture_output=True,
            text=True,
            check=False,
            timeout=30,
        )
        result = subprocess.run(
            ["mdadm", "--assemble", "--force", "--run", devicefile] + members,
            capture_output=True,
            text=True,
            check=False,
            timeout=120,
        )
    except (OSError, subprocess.SubprocessError) as exc:
        log("failed to execute mdadm for %s: %s" % (devicefile, exc))
        return False
    if result.returncode != 0:
        detail = (result.stderr or result.stdout or "").strip()
        log("failed to assemble %s: %s" % (devicefile, detail))
        return False
    log("assembled %s from %s" % (devicefile, " ".join(members)))
    return True


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="Assemble safe inactive RAID 1 arrays at boot."
    )
    parser.add_argument(
        "--mdstat",
        default=DEFAULT_MDSTAT,
        help="path to mdstat (default: %(default)s)",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="parse and report actions without changing arrays",
    )
    args = parser.parse_args(argv)

    try:
        with open(args.mdstat, "r", encoding="utf-8") as handle:
            arrays = parse_mdstat(handle.read())
    except OSError as exc:
        log("cannot read %s: %s" % (args.mdstat, exc))
        return 0

    if not arrays:
        log("no MD arrays found; nothing to do")
        return 0

    for array in arrays:
        if not array.get("inactive"):
            continue
        assessment = assess_array(array)
        if not assessment:
            log("skipping %s: not a recoverable RAID 1 array" % array["devicefile"])
            continue
        assemble_array(
            assessment["devicefile"],
            assessment["members"],
            dry_run=args.dry_run,
        )
    return 0


if __name__ == "__main__":
    if syslog is not None:
        try:
            syslog.openlog(LOG_TAG)
        except OSError:
            pass
    try:
        sys.exit(main())
    finally:
        if syslog is not None:
            try:
                syslog.closelog()
            except OSError:
                pass
