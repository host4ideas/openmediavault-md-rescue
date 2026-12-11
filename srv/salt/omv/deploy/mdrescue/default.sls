# SPDX-License-Identifier: GPL-3.0-only
#
# This file is part of openmediavault-md-rescue.
#
# This state owns:
#   * the optional boot-time RAID 1 assembly service
#   * mdadm.conf ARRAY synchronization (header and mail settings preserved)
#
# The recovery operations themselves are executed by the MdRescue RPC
# service, not by this state.

{% set config = salt['omv_conf.get']('conf.service.mdrescue') %}
{% set enable_boot = config.get('enable_auto_degraded_boot', False) | to_bool %}

mdrescue_mdadm_sync_script:
  file.managed:
    - name: /usr/lib/openmediavault-md-rescue/mdadm-sync.sh
    - source:
      - salt://{{ tpldir }}/files/mdadm-sync.sh
    - user: root
    - group: root
    - mode: '0755'

mdrescue_boot_script:
  file.managed:
    - name: /usr/lib/openmediavault-md-rescue/omv-md-rescue-boot.py
    - source:
      - salt://{{ tpldir }}/files/omv-md-rescue-boot.py
    - user: root
    - group: root
    - mode: '0755'

# Keep the OMV-managed mdadm.conf header intact, replace only the ARRAY
# definitions with the current active arrays.
mdrescue_mdadm_sync:
  cmd.run:
    - name: /usr/lib/openmediavault-md-rescue/mdadm-sync.sh
    - unless: /usr/lib/openmediavault-md-rescue/mdadm-sync.sh --check
    - require:
      - file: mdrescue_mdadm_sync_script

{% if enable_boot %}

mdrescue_boot_service:
  file.managed:
    - name: /etc/systemd/system/omv-md-rescue-assemble.service
    - source:
      - salt://{{ tpldir }}/files/omv-md-rescue-assemble.service
    - user: root
    - group: root
    - mode: '0644'
    - require:
      - file: mdrescue_boot_script

mdrescue_daemon_reload:
  module.run:
    - service.systemctl_reload:
    - onchanges:
      - file: mdrescue_boot_service

mdrescue_boot_enabled:
  service.enabled:
    - name: omv-md-rescue-assemble.service
    - enable: True
    - require:
      - file: mdrescue_boot_service
      - module: mdrescue_daemon_reload

{% else %}

mdrescue_boot_disabled:
  cmd.run:
    - name: systemctl disable --now omv-md-rescue-assemble.service || true
    - onlyif: systemctl is-enabled --quiet omv-md-rescue-assemble.service || systemctl is-active --quiet omv-md-rescue-assemble.service

mdrescue_boot_service:
  file.absent:
    - name: /etc/systemd/system/omv-md-rescue-assemble.service
    - require:
      - cmd: mdrescue_boot_disabled

mdrescue_daemon_reload:
  module.run:
    - service.systemctl_reload:
    - onchanges:
      - file: mdrescue_boot_service

{% endif %}
