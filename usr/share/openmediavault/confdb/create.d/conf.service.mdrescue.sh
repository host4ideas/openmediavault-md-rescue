#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
#
# This file is part of openmediavault-md-rescue.

set -e

. /usr/share/openmediavault/scripts/helper-functions

########################################################################
# Update the configuration.
# <config>
#   <services>
#     <mdrescue>
#       <enable_auto_degraded_boot>0|1</enable_auto_degraded_boot>
#     </mdrescue>
#   </services>
# </config>
########################################################################
if ! omv_config_exists "/config/services/mdrescue"; then
	omv_config_add_node "/config/services" "mdrescue"
fi
if ! omv_config_exists "/config/services/mdrescue/enable_auto_degraded_boot"; then
	omv_config_add_key "/config/services/mdrescue" \
		"enable_auto_degraded_boot" "0"
fi

exit 0
