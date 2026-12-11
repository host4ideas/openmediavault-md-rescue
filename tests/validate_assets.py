#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Validate the static assets that make up the OMV MD rescue package."""

from __future__ import annotations

import glob
import json
import pathlib
import sys
import xml.etree.ElementTree as ET

import yaml

ROOT = pathlib.Path(__file__).resolve().parents[1]

REQUIRED_FILES = [
    "debian/control",
    "debian/changelog",
    "debian/rules",
    "debian/install",
    "debian/postinst",
    "debian/postrm",
    "debian/triggers",
    "debian/source/format",
    "debian/copyright",
    "debian/clean",
    "LICENSE",
    "README.md",
    "docs/banner.svg",
    "usr/share/openmediavault/confdb/create.d/conf.service.mdrescue.sh",
    "usr/share/openmediavault/datamodels/conf.service.mdrescue.json",
    "usr/share/openmediavault/datamodels/rpc.mdrescue.json",
    "usr/share/openmediavault/engined/module/mdrescue.inc",
    "usr/share/openmediavault/engined/rpc/mdrescue.inc",
    "usr/share/openmediavault/workbench/component.d/omv-storage-mdrescue-datatable-page.yaml",
    "usr/share/openmediavault/workbench/component.d/omv-storage-mdrescue-recover-form-page.yaml",
    "usr/share/openmediavault/workbench/component.d/omv-storage-mdrescue-reconnect-form-page.yaml",
    "usr/share/openmediavault/workbench/component.d/omv-storage-mdrescue-settings-form-page.yaml",
    "usr/share/openmediavault/workbench/navigation.d/storage.mdrescue.yaml",
    "usr/share/openmediavault/workbench/route.d/storage.mdrescue.yaml",
    "usr/share/openmediavault/workbench/route.d/storage.mdrescue.recover.yaml",
    "usr/share/openmediavault/workbench/route.d/storage.mdrescue.reconnect.yaml",
    "usr/share/openmediavault/workbench/route.d/storage.mdrescue.settings.yaml",
    "srv/salt/omv/deploy/mdrescue/default.sls",
    "srv/salt/omv/deploy/mdrescue/init.sls",
    "srv/salt/omv/deploy/mdrescue/files/mdadm-sync.sh",
    "srv/salt/omv/deploy/mdrescue/files/omv-md-rescue-boot.py",
    "srv/salt/omv/deploy/mdrescue/files/omv-md-rescue-assemble.service",
]


def fail(message: str) -> None:
    print(f"ERROR: {message}", file=sys.stderr)
    raise SystemExit(1)


def main() -> int:
    for relative in REQUIRED_FILES:
        if not (ROOT / relative).is_file():
            fail(f"required file is missing: {relative}")

    json_files = sorted(ROOT.glob("usr/share/openmediavault/datamodels/*.json"))
    for path in json_files:
        try:
            json.loads(path.read_text(encoding="utf-8"))
        except json.JSONDecodeError as exc:
            fail(f"invalid JSON in {path.relative_to(ROOT)}: {exc}")

    yaml_files = sorted(ROOT.glob("usr/share/openmediavault/workbench/**/*.yaml"))
    for path in yaml_files:
        try:
            yaml.safe_load(path.read_text(encoding="utf-8"))
        except yaml.YAMLError as exc:
            fail(f"invalid YAML in {path.relative_to(ROOT)}: {exc}")

    recover_yaml = yaml.safe_load(
        (
            ROOT
            / "usr/share/openmediavault/workbench/component.d/"
            "omv-storage-mdrescue-recover-form-page.yaml"
        ).read_text(encoding="utf-8")
    )
    recover_fields = recover_yaml["data"]["config"]["fields"]
    wipe_field = next(
        (field for field in recover_fields if field.get("name") == "wipe_disk"),
        None,
    )
    if wipe_field is None:
        fail("the recovery form is missing the wipe_disk field")
    if wipe_field.get("value") is not False:
        fail("the recovery form must default wipe_disk to false")

    datatable_yaml = yaml.safe_load(
        (
            ROOT
            / "usr/share/openmediavault/workbench/component.d/"
            "omv-storage-mdrescue-datatable-page.yaml"
        ).read_text(encoding="utf-8")
    )
    action_texts = {
        action.get("text")
        for action in datatable_yaml["data"]["config"]["actions"]
        if isinstance(action, dict)
    }
    for required_action in (
        "Analyze / dry run",
        "Force assemble (read-only)",
        "Remount read-write",
        "Remount read-only",
        "Reconnect / restore original array",
    ):
        if not any(required_action in str(text) for text in action_texts):
            fail(f"the datatable is missing the action: {required_action}")

    rpc_model = (
        ROOT / "usr/share/openmediavault/datamodels/rpc.mdrescue.json"
    ).read_text(encoding="utf-8")
    for rpc_id in (
        "rpc.mdrescue.forceassemble",
        "rpc.mdrescue.remountreadwrite",
        "rpc.mdrescue.remountreadonly",
        "rpc.mdrescue.analyze",
        "rpc.mdrescue.restorearray",
    ):
        if rpc_id not in rpc_model:
            fail(f"RPC datamodel is missing: {rpc_id}")

    try:
        ET.parse(ROOT / "docs" / "banner.svg")
    except ET.ParseError as exc:
        fail(f"invalid SVG banner: {exc}")

    for line in (ROOT / "debian/install").read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        source = line.split()[0]
        if not glob.glob(str(ROOT / source), recursive=True):
            fail(f"debian/install source does not match any file: {source}")

    rpc = (ROOT / "usr/share/openmediavault/engined/rpc/mdrescue.inc").read_text(
        encoding="utf-8"
    )
    for method in (
        "getArrays",
        "getCandidateDisks",
        "getRecoverableArrays",
        "forceAssemble",
        "remountReadWrite",
        "remountReadOnly",
        "convertSingleDisk",
        "addMember",
        "analyze",
        "restoreArray",
        "updateInitramfs",
        "getSettings",
        "setSettings",
    ):
        if f"function {method}(" not in rpc:
            fail(f"RPC method is missing: {method}")

    format_text = (ROOT / "debian/source/format").read_text(encoding="utf-8").strip()
    if format_text != "3.0 (native)":
        fail(f"unexpected debian/source/format: {format_text}")

    print(
        f"Validated {len(REQUIRED_FILES)} required files, "
        f"{len(json_files)} JSON datamodels, {len(yaml_files)} Workbench YAML "
        "files, the SVG banner and the RPC method surface."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
