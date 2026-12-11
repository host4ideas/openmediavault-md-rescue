#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
#
# This file is part of openmediavault-md-rescue.
#
# Synchronize the ARRAY definitions in /etc/mdadm/mdadm.conf with the
# currently active arrays while preserving the OMV-managed header,
# HOMEHOST, MAILADDR/MAILFROM and PROGRAM directives.
#
# Usage:
#   mdadm-sync.sh            update the file
#   mdadm-sync.sh --check    exit 0 if the file is already current

set -eu

CONF="${MDADM_CONF:-/etc/mdadm/mdadm.conf}"
TMP="$(mktemp "${TMPDIR:-/tmp}/mdadm-sync.XXXXXX")"
trap 'rm -f "$TMP"' EXIT HUP INT TERM

# Preserve everything except existing array definitions.
if [ -f "$CONF" ]; then
	awk '!/^[[:space:]]*ARRAY[[:space:]]/' "$CONF" >"$TMP"
else
	: >"$TMP"
fi

# Make sure the current array lines start on a new line.
if [ -s "$TMP" ] && [ "$(tail -c 1 "$TMP" | wc -l)" -eq 0 ]; then
	printf '\n' >>"$TMP"
fi

mdadm --detail --scan >>"$TMP"

if [ "${1:-}" = "--check" ]; then
	if cmp -s "$TMP" "$CONF"; then
		exit 0
	fi
	exit 1
fi

install -m 0644 -o root -g root "$TMP" "$CONF"
