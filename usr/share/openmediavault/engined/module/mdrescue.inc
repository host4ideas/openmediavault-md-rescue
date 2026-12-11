<?php

/**
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * This file is part of openmediavault-md-rescue.
 */

namespace Engined\Module;

/**
 * Deploy the MD rescue helper service and synchronize mdadm.conf.
 *
 * The actual recovery operations are executed by the MdRescue RPC service.
 * This module only owns the optional boot-time safety service and the
 * mdadm.conf synchronization state.
 */
class MdRescue extends \OMV\Engine\Module\ServiceAbstract implements \OMV\Engine\Notify\IListener
{
    public function getName()
    {
        return "mdrescue";
    }

    public function getDescription()
    {
        return gettext("Multiple Device (Rescue & Recovery)");
    }

    /**
     * Run after the official mdadm module so its mdadm.conf template is
     * already in place before the array definitions are synchronized.
     */
    public function deployAfter(): array
    {
        return ["mdadm"];
    }

    public function bindListeners(\OMV\Engine\Notify\Dispatcher $dispatcher)
    {
        $dispatcher->addListener(
            OMV_NOTIFY_MODIFY,
            "org.openmediavault.conf.service.mdrescue",
            [$this, "setDirty"]
        );
        // The official mdadm module creates/modifies transient device
        // configuration objects after create/grow/add/remove operations.
        // Keep the mdadm.conf overlay synchronized after those events.
        $dispatcher->addListener(
            OMV_NOTIFY_CREATE | OMV_NOTIFY_MODIFY | OMV_NOTIFY_DELETE,
            "org.openmediavault.conf.system.mdadm.device",
            [$this, "setDirty"]
        );
    }
}
