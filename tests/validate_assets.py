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
    "usr/share/openmediavault/workbench/component.d/omv-storage-mdrescue-settings-form-page.yaml",
    "usr/share/openmediavault/workbench/navigation.d/storage.mdrescue.yaml",
    "usr/share/openmediavault/workbench/route.d/storage.mdrescue.yaml",
    "usr/share/openmediavault/workbench/route.d/storage.mdrescue.recover.yaml",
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
        "forceAssemble",
        "convertSingleDisk",
        "addMember",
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
