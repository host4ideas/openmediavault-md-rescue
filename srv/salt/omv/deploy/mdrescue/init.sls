# SPDX-License-Identifier: GPL-3.0-only
#
# This file is part of openmediavault-md-rescue.

# Make sure custom Jinja filters are registered.
{% set _ = salt['omv_utils.register_jinja_filters']() %}

include:
  - .{{ salt['pillar.get']('deploy_mdrescue', 'default') }}
