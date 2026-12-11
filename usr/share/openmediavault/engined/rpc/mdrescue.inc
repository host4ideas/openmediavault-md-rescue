<?php

/**
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * This file is part of openmediavault-md-rescue.
 */

namespace Engined\Rpc;

require_once("openmediavault/functions.inc");

class OMVRpcServiceMdRescue extends \OMV\Rpc\ServiceAbstract
{
    const MDSTAT_FILE = "/proc/mdstat";
    const MDADM_CONF = "/etc/mdadm/mdadm.conf";
    const MDADM_SYNC = "/usr/lib/openmediavault-md-rescue/mdadm-sync.sh";

    public function getName()
    {
        return "MdRescue";
    }

    public function initialize()
    {
        $this->registerMethod("getArrays");
        $this->registerMethod("getCandidateDisks");
        $this->registerMethod("getRecoverableArrays");
        $this->registerMethod("forceAssemble");
        $this->registerMethod("remountReadWrite");
        $this->registerMethod("remountReadOnly");
        $this->registerMethod("convertSingleDisk");
        $this->registerMethod("addMember");
        $this->registerMethod("analyze");
        $this->registerMethod("restoreArray");
        $this->registerMethod("updateInitramfs");
        $this->registerMethod("getSettings");
        $this->registerMethod("setSettings");
    }

    /**
     * Return all active and inactive MD arrays known to the kernel.
     *
     * This deliberately does not use StorageDeviceMd::enumerateObjects()
     * because inactive arrays do not necessarily have a /dev/mdX device
     * node and are therefore invisible to that API.
     */
    public function getArrays($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $result = [];
        foreach ($this->getMdstatArrays() as $array) {
            $result[] = $this->buildArrayObject($array);
        }
        usort($result, function ($a, $b) {
            return strnatcmp($a['devicefile'], $b['devicefile']);
        });
        return $result;
    }

    /**
     * Return physical disks and partitions that are not mounted, not used
     * as swap and not currently members of any MD array.
     */
    public function getCandidateDisks($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $result = [];
        $this->collectCandidateDisks($this->getLsblkNodes(), null, $result);
        usort($result, function ($a, $b) {
            return strnatcmp($a['devicefile'], $b['devicefile']);
        });
        return $result;
    }

    /**
     * Scan all attached block devices for MD metadata and return the arrays
     * that can be restored from the currently visible members. This includes
     * arrays that are not listed in /proc/mdstat because they are fully
     * disconnected or were never auto-assembled.
     */
    public function getRecoverableArrays($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        return $this->scanRecoverableArrays();
    }

    /**
     * Force-assemble an inactive array and mount its filesystem read-only.
     */
    public function forceAssemble($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $params = is_array($params) ? $params : [];
        $this->normalizeBooleanParams($params, ["read_only"]);
        $this->validateMethodParams($params, "rpc.mdrescue.forceassemble");
        $devicefile = $params['devicefile'];
        $readOnly = array_key_exists("read_only", $params) ?
            (bool) $params['read_only'] : true;
        $this->assertMdDevice($devicefile);
        $this->assertInactiveArray($devicefile);

        return $this->execBgProc(function (
            $bgStatusFilename,
            $bgOutputFilename
        ) use ($devicefile, $readOnly) {
            $this->forceAssembleInternal(
                $devicefile,
                $readOnly,
                $bgOutputFilename
            );
        });
    }

    /**
     * Make an array that was assembled read-only writable again.
     */
    public function remountReadWrite($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $this->validateMethodParams(
            $params,
            "rpc.mdrescue.remountreadwrite"
        );
        $devicefile = $params['devicefile'];
        $this->assertMdDevice($devicefile);

        return $this->execBgProc(function (
            $bgStatusFilename,
            $bgOutputFilename
        ) use ($devicefile) {
            $this->remountReadWriteInternal(
                $devicefile,
                $bgOutputFilename
            );
        });
    }

    /**
     * Protect an active array by remounting its filesystem read-only.
     */
    public function remountReadOnly($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $this->validateMethodParams(
            $params,
            "rpc.mdrescue.remountreadonly"
        );
        $devicefile = $params['devicefile'];
        $this->assertMdDevice($devicefile);

        return $this->execBgProc(function (
            $bgStatusFilename,
            $bgOutputFilename
        ) use ($devicefile) {
            $this->remountReadOnlyInternal(
                $devicefile,
                $bgOutputFilename
            );
        });
    }

    /**
     * Permanently convert a degraded two-disk RAID 1 into a one-disk array.
     */
    public function convertSingleDisk($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $this->validateMethodParams($params, "rpc.mdrescue.convertsingledisk");
        $devicefile = $params['devicefile'];
        $this->assertMdDevice($devicefile);
        $this->assertConvertibleArray($devicefile);

        return $this->execBgProc(function (
            $bgStatusFilename,
            $bgOutputFilename
        ) use ($devicefile) {
            $this->convertSingleDiskInternal($devicefile, $bgOutputFilename);
        });
    }

    /**
     * Wipe/clone a replacement disk, add it to a degraded RAID 1 and start
     * the rebuild.
     */
    public function addMember($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $params = is_array($params) ? $params : [];
        $this->normalizeBooleanParams($params, [
            "wipe_disk",
            "clone_partitions"
        ]);
        $this->validateMethodParams($params, "rpc.mdrescue.addmember");
        $mdDevice = $params['md_device'];
        $diskDevice = $params['disk_device'];
        $wipeDisk = (bool) $params['wipe_disk'];
        $clonePartitions = (bool) $params['clone_partitions'];
        $this->assertMdDevice($mdDevice);
        $this->assertBlockDevice($diskDevice);
        $array = $this->assertRecoverableArray($mdDevice);
        $this->assertCandidateSafe(
            $array,
            $diskDevice,
            $wipeDisk,
            $clonePartitions
        );

        return $this->execBgProc(function (
            $bgStatusFilename,
            $bgOutputFilename
        ) use ($mdDevice, $diskDevice, $wipeDisk, $clonePartitions) {
            $this->addMemberInternal(
                $mdDevice,
                $diskDevice,
                $wipeDisk,
                $clonePartitions,
                $bgOutputFilename
            );
        });
    }

    /**
     * Explain what a recovery action would do without changing anything.
     */
    public function analyze($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $params = is_array($params) ? $params : [];
        $this->normalizeBooleanParams($params, [
            "wipe_disk",
            "clone_partitions"
        ]);
        if (array_key_exists("disk_device", $params) &&
                "" === trim((string) $params['disk_device'])) {
            unset($params['disk_device']);
        }
        $this->validateMethodParams($params, "rpc.mdrescue.analyze");

        return $this->execBgProc(function (
            $bgStatusFilename,
            $bgOutputFilename
        ) use ($params) {
            $this->analyzeInternal($params, $bgOutputFilename);
        });
    }

    /**
     * Assemble a detected but inactive array from its visible members
     * without wiping, growing, shrinking or recreating it.
     */
    public function restoreArray($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $params = is_array($params) ? $params : [];
        $this->validateMethodParams($params, "rpc.mdrescue.restorearray");
        $uuid = trim((string) $params['uuid']);

        return $this->execBgProc(function (
            $bgStatusFilename,
            $bgOutputFilename
        ) use ($uuid) {
            $this->restoreArrayInternal($uuid, $bgOutputFilename);
        });
    }

    /**
     * Regenerate mdadm.conf and update the initramfs.
     */
    public function updateInitramfs($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        if (!is_array($params)) {
            $params = [];
        }
        $this->validateMethodParams($params, "rpc.mdrescue.updateinitramfs");

        return $this->execBgProc(function (
            $bgStatusFilename,
            $bgOutputFilename
        ) {
            $this->syncMdadmConf($bgOutputFilename);
            $this->runInitramfs($bgOutputFilename);
        });
    }

    public function getSettings($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $db = \OMV\Config\Database::getInstance();
        $object = $db->get("conf.service.mdrescue");
        return $object->getAssoc();
    }

    public function setSettings($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $params = is_array($params) ? $params : [];
        $this->normalizeBooleanParams($params, [
            "enable_auto_degraded_boot"
        ]);
        $this->validateMethodParams($params, "rpc.mdrescue.setsettings");
        $db = \OMV\Config\Database::getInstance();
        $object = $db->get("conf.service.mdrescue");
        $object->setAssoc($params);
        $db->set($object);
        // The module listener also marks the module dirty; this explicit
        // call keeps the pending-changes banner working immediately after
        // a package upgrade.
        $moduleMngr = \OMV\Engine\Module\Manager::getInstance();
        $moduleMngr->setModuleDirty("mdrescue");
        return $object->getAssoc();
    }

    /* ---------------------------------------------------------------------
     * /proc/mdstat and mdadm parsing
     * ------------------------------------------------------------------ */

    private function getMdstatArrays()
    {
        $lines = @file(self::MDSTAT_FILE, FILE_IGNORE_NEW_LINES);
        if (false === $lines) {
            throw new \OMV\Exception(
                "Failed to read %s.",
                self::MDSTAT_FILE
            );
        }
        $arrays = [];
        $current = null;
        foreach ($lines as $line) {
            if (preg_match('/^(md\d+)\s*:\s*(.*)$/', $line, $matches)) {
                if (is_array($current)) {
                    $arrays[$current['name']] = $current;
                }
                $current = $this->parseMdstatHeader(
                    $matches[1],
                    $matches[2]
                );
                continue;
            }
            if (is_array($current)) {
                $this->parseMdstatLine($current, $line);
            }
        }
        if (is_array($current)) {
            $arrays[$current['name']] = $current;
        }
        return $arrays;
    }

    private function parseMdstatHeader($name, $rest)
    {
        $rest = trim($rest);
        $array = [
            "name" => $name,
            "devicefile" => sprintf("/dev/%s", $name),
            "active" => (1 === preg_match('/\bactive\b/', $rest)),
            "inactive" => (1 === preg_match('/\binactive\b/', $rest)),
            "level" => "",
            "raid_devices" => null,
            "active_devices" => null,
            "members" => [],
            "syncaction" => "idle",
            "syncprogress" => null,
            "syncspeed" => null,
            "synceta" => null,
            "blocks" => null
        ];
        if (preg_match(
            '/\b(raid\d+|linear|multipath|faulty|container)\b/',
            $rest,
            $matches
        )) {
            $array['level'] = strtolower($matches[1]);
        }
        if (preg_match('/\[(\d+)\/(\d+)\]/', $rest, $matches)) {
            $array['raid_devices'] = intval($matches[1]);
            $array['active_devices'] = intval($matches[2]);
        }
        if (preg_match_all(
            '/([A-Za-z0-9._-]+)\[(\d+)\](?:\(([FSR])\))?/',
            $rest,
            $matches,
            PREG_SET_ORDER
        )) {
            foreach ($matches as $match) {
                $flag = isset($match[3]) ? $match[3] : "";
                $state = "active";
                if ("F" === $flag) {
                    $state = "faulty";
                } elseif ("S" === $flag) {
                    $state = "spare";
                } elseif ("R" === $flag) {
                    $state = "replacement";
                }
                $array['members'][] = [
                    "devicefile" => sprintf("/dev/%s", $match[1]),
                    "slot" => intval($match[2]),
                    "state" => $state
                ];
            }
        }
        return $array;
    }

    private function parseMdstatLine(array &$array, $line)
    {
        if (preg_match(
            '/\b(resync|recovery|reshape|check|repair)\s*=\s*([0-9.]+)%/i',
            $line,
            $matches
        )) {
            $array['syncaction'] = strtolower($matches[1]);
            $array['syncprogress'] = floatval($matches[2]);
        }
        if (preg_match('/\bspeed=([^\s]+)/', $line, $matches)) {
            $array['syncspeed'] = $matches[1];
        }
        if (preg_match('/\bfinish=([^\s]+)/', $line, $matches)) {
            $array['synceta'] = $matches[1];
        }
        if (preg_match('/^\s*(\d+)\s+blocks\b/', $line, $matches)) {
            $array['blocks'] = intval($matches[1]);
        }
        if (preg_match('/\[(\d+)\/(\d+)\]/', $line, $matches)) {
            if (is_null($array['raid_devices'])) {
                $array['raid_devices'] = intval($matches[1]);
            }
            if (is_null($array['active_devices'])) {
                $array['active_devices'] = intval($matches[2]);
            }
        }
    }

    private function getMdDetail($devicefile)
    {
        $output = [];
        $exitStatus = $this->runProcess(
            sprintf(
                "mdadm --detail %s",
                escapeshellarg($devicefile)
            ),
            $output,
            true
        );
        if (0 !== $exitStatus) {
            return null;
        }
        $detail = [
            "members" => [],
            "level" => "",
            "state" => "",
            "raid_devices" => null,
            "total_devices" => null,
            "active_devices" => null,
            "working_devices" => null,
            "failed_devices" => null,
            "spare_devices" => null,
            "uuid" => "",
            "name" => "",
            "layout" => "",
            "array_size" => "",
            "used_dev_size" => ""
        ];
        $inMembers = false;
        foreach ($output as $line) {
            if (preg_match('/^\s*Raid Level\s*:\s*(\S+)/', $line, $m)) {
                $detail['level'] = strtolower(trim($m[1]));
            } elseif (preg_match('/^\s*Raid Devices\s*:\s*(\d+)/', $line, $m)) {
                $detail['raid_devices'] = intval($m[1]);
            } elseif (preg_match('/^\s*Total Devices\s*:\s*(\d+)/', $line, $m)) {
                $detail['total_devices'] = intval($m[1]);
            } elseif (preg_match('/^\s*Active Devices\s*:\s*(\d+)/', $line, $m)) {
                $detail['active_devices'] = intval($m[1]);
            } elseif (preg_match('/^\s*Working Devices\s*:\s*(\d+)/', $line, $m)) {
                $detail['working_devices'] = intval($m[1]);
            } elseif (preg_match('/^\s*Failed Devices\s*:\s*(\d+)/', $line, $m)) {
                $detail['failed_devices'] = intval($m[1]);
            } elseif (preg_match('/^\s*Spare Devices\s*:\s*(\d+)/', $line, $m)) {
                $detail['spare_devices'] = intval($m[1]);
            } elseif (preg_match('/^\s*State\s*:\s*(.+)$/', $line, $m)) {
                $detail['state'] = trim($m[1]);
            } elseif (preg_match('/^\s*UUID\s*:\s*(.+)$/', $line, $m)) {
                $detail['uuid'] = trim($m[1], "'\"");
            } elseif (preg_match('/^\s*Name\s*:\s*(.+)$/', $line, $m)) {
                $detail['name'] = trim($m[1]);
            } elseif (preg_match('/^\s*Layout\s*:\s*(.+)$/', $line, $m)) {
                $detail['layout'] = strtolower(trim($m[1]));
            } elseif (preg_match('/^\s*Array Size\s*:\s*(.+)$/', $line, $m)) {
                $detail['array_size'] = trim($m[1]);
            } elseif (preg_match('/^\s*Used Dev Size\s*:\s*(.+)$/', $line, $m)) {
                $detail['used_dev_size'] = trim($m[1]);
            } elseif (preg_match(
                '/^\s*Number\s+Major\s+Minor\s+RaidDevice\s+State\s*$/',
                $line
            )) {
                $inMembers = true;
            } elseif ($inMembers) {
                $parts = preg_split('/\s+/', trim($line));
                if (count($parts) < 5) {
                    continue;
                }
                if (!preg_match('/^(\d+|-)$/', $parts[0])) {
                    continue;
                }
                $stateParts = array_slice($parts, 4);
                $memberDevice = null;
                $last = end($stateParts);
                if (is_string($last) && 0 === strpos($last, "/dev/")) {
                    $memberDevice = array_pop($stateParts);
                }
                $memberState = trim(implode(" ", $stateParts));
                if ("" === $memberState) {
                    $memberState = "unknown";
                }
                $detail['members'][] = [
                    "number" => $parts[0],
                    "major" => $parts[1],
                    "minor" => $parts[2],
                    "slot" => $parts[3],
                    "state" => $memberState,
                    "devicefile" => $memberDevice
                ];
            }
        }
        if (is_null($detail['active_devices'])) {
            $detail['active_devices'] = 0;
            foreach ($detail['members'] as $member) {
                if (false !== strpos(strtolower($member['state']), "active")) {
                    $detail['active_devices']++;
                }
            }
        }
        return $detail;
    }

    private function getMdExamine($devicefile)
    {
        $output = [];
        $exitStatus = $this->runProcess(
            sprintf(
                "mdadm --examine %s",
                escapeshellarg($devicefile)
            ),
            $output,
            true
        );
        if (0 !== $exitStatus) {
            return null;
        }
        $detail = [
            "members" => [],
            "level" => "",
            "state" => "",
            "raid_devices" => null,
            "total_devices" => null,
            "uuid" => "",
            "name" => "",
            "layout" => "",
            "device_uuid" => "",
            "device_role" => "",
            "slot" => null,
            "events" => null
        ];
        foreach ($output as $line) {
            if (!preg_match('/^\s*([^:]+?)\s*:\s*(.*)$/', $line, $m)) {
                continue;
            }
            $key = trim($m[1]);
            $value = trim($m[2]);
            switch ($key) {
                case "Level":
                    $detail['level'] = strtolower($value);
                    break;
                case "State":
                    $detail['state'] = strtolower($value);
                    break;
                case "Raid Devices":
                    $detail['raid_devices'] = intval($value);
                    break;
                case "Total Devices":
                    $detail['total_devices'] = intval($value);
                    break;
                case "Array UUID":
                    $detail['uuid'] = trim($value, "'\"");
                    break;
                case "Name":
                    $detail['name'] = trim($value, "'\"");
                    break;
                case "Layout":
                    $detail['layout'] = strtolower($value);
                    break;
                case "Device UUID":
                    $detail['device_uuid'] = $value;
                    break;
                case "Device Role":
                    $detail['device_role'] = strtolower($value);
                    if (preg_match('/(\d+)/', $value, $slotMatch)) {
                        $detail['slot'] = intval($slotMatch[1]);
                    }
                    break;
                case "Slot":
                    $detail['slot'] = intval($value);
                    break;
                case "Events":
                    $detail['events'] = intval($value);
                    break;
            }
        }
        return $detail;
    }

    /* ---------------------------------------------------------------------
     * Array model
     * ------------------------------------------------------------------ */

    private function buildArrayObject(array $array)
    {
        $devicefile = $array['devicefile'];
        $detail = null;
        $examine = null;
        if (!$array['inactive']) {
            $detail = $this->getMdDetail($devicefile);
        }
        if (is_null($detail) && !empty($array['members'])) {
            foreach ($array['members'] as $member) {
                if ($this->isBlockDevice($member['devicefile'])) {
                    $examine = $this->getMdExamine($member['devicefile']);
                    if (!is_null($examine)) {
                        break;
                    }
                }
            }
        }
        $level = $array['level'];
        if ("" === $level && !is_null($detail)) {
            $level = $detail['level'];
        }
        if ("" === $level && !is_null($examine)) {
            $level = $examine['level'];
        }
        if ("" === $level) {
            $level = "unknown";
        }
        $raidDevices = $array['raid_devices'];
        if (is_null($raidDevices) && !is_null($detail)) {
            $raidDevices = $detail['raid_devices'];
        }
        if (is_null($raidDevices) && !is_null($examine)) {
            $raidDevices = $examine['raid_devices'];
        }
        $raidDevicesKnown = !is_null($raidDevices);
        if (is_null($raidDevices)) {
            $raidDevices = count($array['members']);
        }
        $layout = "";
        if (!is_null($detail) && !empty($detail['layout'])) {
            $layout = $detail['layout'];
        } elseif (!is_null($examine) && !empty($examine['layout'])) {
            $layout = $examine['layout'];
        }
        $activeDevices = $array['active_devices'];
        if (is_null($activeDevices) && !is_null($detail)) {
            $activeDevices = $detail['active_devices'];
        }
        if (is_null($activeDevices)) {
            $activeDevices = 0;
        }
        if ($array['inactive']) {
            $activeDevices = 0;
        }
        $members = $array['members'];
        if (!is_null($detail) && !empty($detail['members'])) {
            $members = $detail['members'];
        }
        $syncaction = $array['syncaction'];
        if ("idle" === $syncaction && !is_null($detail)) {
            $detailState = strtolower($detail['state']);
            if (false !== strpos($detailState, "recover")) {
                $syncaction = "recovery";
            } elseif (false !== strpos($detailState, "resync")) {
                $syncaction = "resync";
            } elseif (false !== strpos($detailState, "reshape")) {
                $syncaction = "reshape";
            }
        }
        $state = $this->normalizeState($array['inactive'] ?
            "inactive" : (is_null($detail) ? "unknown" : $detail['state']));
        if (("idle" !== $syncaction) && ("inactive" !== $state)) {
            $state = "recovering";
        }
        $spareDevices = 0;
        if (!is_null($detail) && !is_null($detail['spare_devices'])) {
            $spareDevices = intval($detail['spare_devices']);
        }
        $fsState = $this->getFilesystemState($devicefile);
        $devices = [];
        foreach ($members as $member) {
            $memberDevice = isset($member['devicefile']) ?
                $member['devicefile'] : null;
            $memberState = isset($member['state']) ?
                $member['state'] : "unknown";
            if (empty($memberDevice)) {
                $memberDevice = "missing";
            }
            $devices[] = sprintf("%s (%s)", $memberDevice, $memberState);
        }
        $synctext = "idle";
        if ("idle" !== $syncaction) {
            $synctext = ucfirst($syncaction);
            if (!is_null($array['syncprogress'])) {
                $synctext .= sprintf(" %.1f%%", $array['syncprogress']);
            }
            if (!empty($array['syncspeed'])) {
                $synctext .= " · " . $array['syncspeed'];
            }
        }
        $statetext = $state;
        if (!is_null($detail) && !empty($detail['state'])) {
            $statetext = $detail['state'];
        }
        $size = "";
        if (!is_null($detail) && !empty($detail['array_size'])) {
            $size = $detail['array_size'];
        } elseif (!is_null($array['blocks'])) {
            $size = $this->binarySize($array['blocks'] * 1024);
        }
        $presentMembers = 0;
        foreach ($members as $member) {
            $memberDevice = isset($member['devicefile']) ?
                $member['devicefile'] : null;
            if (!empty($memberDevice) &&
                    $this->isBlockDevice($memberDevice)) {
                $presentMembers++;
            }
        }
        $missingDevices = max(
            0,
            intval($raidDevices) - $presentMembers
        );
        $minimumMembers = $this->getMinimumMembers(
            $level,
            $raidDevices,
            $layout
        );
        $recoveryReason = "";
        if ($array['inactive']) {
            if (!$raidDevicesKnown) {
                $recoveryReason = "The array size is unknown; refusing to guess.";
            } else {
                $recoveryReason = $this->getRecoveryReason(
                    $level,
                    $raidDevices,
                    $presentMembers,
                    $layout
                );
            }
        }
        $canForce = $array['inactive'] &&
            ("" === $recoveryReason) &&
            $this->canAssembleReadOnly(
                $level,
                $raidDevices,
                $presentMembers,
                $layout
            );
        $canConvert = $raidDevicesKnown &&
            (!$array['inactive']) &&
            $this->isRaid1Level($level) &&
            (2 === intval($raidDevices)) &&
            (1 === intval($activeDevices)) &&
            (0 === $spareDevices) &&
            ("idle" === $syncaction);
        $canAdd = $raidDevicesKnown &&
            (!$array['inactive']) &&
            $this->isRaid1Level($level) &&
            in_array(intval($raidDevices), [1, 2], true) &&
            (1 === intval($activeDevices)) &&
            (0 === $spareDevices) &&
            ("idle" === $syncaction);
        $canRemount = $fsState['mounted'] && $fsState['readonly'] &&
            ("inactive" !== $state);
        $canProtect = $fsState['mounted'] && !$fsState['readonly'] &&
            ("inactive" !== $state);
        return [
            "name" => $array['name'],
            "devicefile" => $devicefile,
            "level" => $level,
            "layout" => $layout,
            "state" => $state,
            "statetext" => $statetext,
            "active_devices" => intval($activeDevices),
            "total_devices" => intval($raidDevices),
            "raid_devices" => intval($raidDevices),
            "missing_devices" => $missingDevices,
            "minimum_members" => $minimumMembers,
            "spare_devices" => $spareDevices,
            "devicestext" => sprintf(
                "%d / %d",
                intval($activeDevices),
                intval($raidDevices)
            ),
            "devices" => $devices,
            "memberdetails" => $members,
            "syncaction" => $syncaction,
            "syncprogress" => $array['syncprogress'],
            "syncspeed" => $array['syncspeed'],
            "synceta" => $array['synceta'],
            "synctext" => $synctext,
            "size" => $size,
            "uuid" => is_null($detail) ?
                (is_null($examine) ? "" : $examine['uuid']) :
                $detail['uuid'],
            "mounted" => $fsState['mounted'],
            "mountpoint" => $fsState['mountpoint'],
            "mountoptions" => $fsState['options'],
            "readonly" => $fsState['readonly'],
            "filesystem" => $fsState['type'],
            "degraded" => ($missingDevices > 0),
            "recovery_reason" => $recoveryReason,
            "can_force_assemble" => $canForce,
            "can_remount_rw" => $canRemount,
            "can_remount_ro" => $canProtect,
            "can_convert_single" => $canConvert,
            "can_add_member" => $canAdd,
            "description" => sprintf(
                "%s (%s, %s, %d/%d%s)",
                $devicefile,
                strtoupper($level),
                $state,
                intval($activeDevices),
                intval($raidDevices),
                ($missingDevices > 0) ?
                    sprintf(", missing %d", $missingDevices) : ""
            )
        ];
    }

    private function normalizeState($state)
    {
        $state = strtolower(trim((string) $state));
        if (false !== strpos($state, "inactive")) {
            return "inactive";
        }
        if (false !== strpos($state, "degraded")) {
            return "degraded";
        }
        if (false !== strpos($state, "recover") ||
                false !== strpos($state, "resync") ||
                false !== strpos($state, "reshape")) {
            return "recovering";
        }
        if (false !== strpos($state, "clean")) {
            return "clean";
        }
        if (false !== strpos($state, "active")) {
            return "active";
        }
        return "unknown";
    }

    private function isRaid1Level($level)
    {
        return in_array(strtolower($level), ["raid1", "mirror"], true);
    }

    private function isSupportedReadOnlyLevel($level)
    {
        return in_array(
            strtolower($level),
            ["raid1", "mirror", "raid5", "raid6", "raid10"],
            true
        );
    }

    private function getRaid10Copies($layout)
    {
        if (preg_match(
            '/(?:near|far|offset)\s*=\s*(\d+)/',
            strtolower((string) $layout),
            $matches
        )) {
            return max(1, intval($matches[1]));
        }
        // mdadm defaults to near=2.
        return 2;
    }

    private function getMinimumMembers($level, $raidDevices, $layout = "")
    {
        $raidDevices = intval($raidDevices);
        if ($raidDevices <= 0) {
            return 1;
        }
        switch (strtolower($level)) {
            case "raid1":
            case "mirror":
                return 1;
            case "raid5":
                return max(1, $raidDevices - 1);
            case "raid6":
                return max(1, $raidDevices - 2);
            case "raid10":
                $copies = $this->getRaid10Copies($layout);
                return max(1, $raidDevices - ($copies - 1));
            default:
                return $raidDevices;
        }
    }

    private function canAssembleReadOnly(
        $level,
        $raidDevices,
        $availableMembers,
        $layout = ""
    ) {
        $level = strtolower((string) $level);
        $raidDevices = intval($raidDevices);
        $availableMembers = intval($availableMembers);
        if ($raidDevices <= 0) {
            return false;
        }
        if ("raid0" === $level) {
            // RAID 0 has no redundancy. It may only be assembled when every
            // member is present; a degraded RAID 0 must never be started.
            return ($availableMembers >= $raidDevices);
        }
        if (!$this->isSupportedReadOnlyLevel($level)) {
            return false;
        }
        return ($availableMembers >= $this->getMinimumMembers(
            $level,
            $raidDevices,
            $layout
        ));
    }

    private function getRecoveryReason(
        $level,
        $raidDevices,
        $availableMembers,
        $layout = ""
    ) {
        $level = strtolower((string) $level);
        $raidDevices = intval($raidDevices);
        $availableMembers = intval($availableMembers);
        if ($raidDevices <= 0) {
            return "The array size is unknown; refusing to guess.";
        }
        if ("raid0" === $level) {
            if ($availableMembers >= $raidDevices) {
                return "";
            }
            return sprintf(
                "RAID 0 has no redundancy. All %d members are required, but only %d are available. Reconnect the missing disk(s); do not force-assemble this array.",
                $raidDevices,
                $availableMembers
            );
        }
        if (!$this->isSupportedReadOnlyLevel($level)) {
            return sprintf(
                "The RAID level '%s' is not supported for read-only recovery.",
                $level
            );
        }
        $minimum = $this->getMinimumMembers(
            $level,
            $raidDevices,
            $layout
        );
        if ($availableMembers < $minimum) {
            if ("raid10" === $level) {
                return sprintf(
                    "RAID 10 recovery is layout-dependent and conservative: %d available, %d required. Reconnect more original members.",
                    $availableMembers,
                    $minimum
                );
            }
            return sprintf(
                "Not enough members for a safe read-only assembly: %d available, %d required.",
                $availableMembers,
                $minimum
            );
        }
        return "";
    }

    private function getFilesystemState($devicefile)
    {
        $result = [
            "mounted" => false,
            "mountpoint" => "",
            "type" => "",
            "options" => "",
            "readonly" => false
        ];
        try {
            $fs = new \OMV\System\Filesystem\Filesystem($devicefile);
            if (!$fs->exists()) {
                return $result;
            }
            $mountpoint = $fs->getMountPoint();
            $result['mounted'] = (false !== $mountpoint) &&
                ("" !== $mountpoint);
            $result['mountpoint'] = $result['mounted'] ?
                $mountpoint : "";
            $result['type'] = $fs->getType();
            if ($result['mounted']) {
                $result['options'] = $this->getMountOptions($mountpoint);
                $result['readonly'] = $this->isReadOnlyMountOptions(
                    $result['options']
                );
            }
        } catch (\Throwable $e) {
            // Inactive arrays have no block device or filesystem probe.
        }
        return $result;
    }

    private function getMountOptions($mountpoint)
    {
        if (empty($mountpoint)) {
            return "";
        }
        $output = [];
        $exitStatus = $this->runProcess(
            sprintf(
                "findmnt -n -o OPTIONS --target %s",
                escapeshellarg($mountpoint)
            ),
            $output,
            true
        );
        if (0 !== $exitStatus) {
            return "";
        }
        return trim(implode(" ", $output));
    }

    private function isReadOnlyMountOptions($options)
    {
        foreach (preg_split('/[,\s]+/', strtolower((string) $options)) as $option) {
            if ("ro" === $option) {
                return true;
            }
        }
        return false;
    }

    private function getArrayByDevice($devicefile)
    {
        if (!preg_match('/^\/dev\/(md\d+)$/', $devicefile, $matches)) {
            return null;
        }
        $arrays = $this->getMdstatArrays();
        if (!array_key_exists($matches[1], $arrays)) {
            return null;
        }
        return $this->buildArrayObject($arrays[$matches[1]]);
    }

    private function assertMdDevice($devicefile)
    {
        if (!preg_match('/^\/dev\/md\d+$/', (string) $devicefile)) {
            throw new \OMV\ConstraintException(
                "The device must be an MD array such as /dev/md0."
            );
        }
    }

    private function assertBlockDevice($devicefile)
    {
        if (!preg_match('/^\/dev\/[A-Za-z0-9._-]+$/', (string) $devicefile)) {
            throw new \OMV\ConstraintException(
                "The disk device is not a valid block device path."
            );
        }
        if (!$this->isBlockDevice($devicefile)) {
            throw new \OMV\ConstraintException(
                "The block device '%s' does not exist.",
                $devicefile
            );
        }
    }

    private function isBlockDevice($devicefile)
    {
        return is_block_device($devicefile);
    }

    private function assertInactiveArray($devicefile)
    {
        $array = $this->getArrayByDevice($devicefile);
        if (is_null($array)) {
            throw new \OMV\ConstraintException(
                "The MD array '%s' was not found in /proc/mdstat.",
                $devicefile
            );
        }
        if ("inactive" !== $array['state']) {
            throw new \OMV\ConstraintException(
                "Only inactive arrays can be force-assembled."
            );
        }
        $members = $this->getPresentMemberPaths($array);
        if (empty($members)) {
            throw new \OMV\ConstraintException(
                "The inactive array has no detected member devices."
            );
        }
        $reason = isset($array['recovery_reason']) ?
            $array['recovery_reason'] : "";
        if ("" === $reason) {
            $reason = $this->getRecoveryReason(
                $array['level'],
                $array['raid_devices'],
                count($members),
                isset($array['layout']) ? $array['layout'] : ""
            );
        }
        if ("" !== $reason) {
            throw new \OMV\ConstraintException($reason);
        }
        return $array;
    }

    private function getPresentMemberPaths(array $array)
    {
        $result = [];
        $members = isset($array['memberdetails']) ?
            $array['memberdetails'] : [];
        foreach ($members as $member) {
            $devicefile = isset($member['devicefile']) ?
                $member['devicefile'] : null;
            if (!empty($devicefile) &&
                    $this->isBlockDevice($devicefile)) {
                $result[] = $devicefile;
            }
        }
        return array_values(array_unique($result));
    }

    private function assertConvertibleArray($devicefile)
    {
        $array = $this->getArrayByDevice($devicefile);
        if (is_null($array)) {
            throw new \OMV\ConstraintException(
                "The MD array '%s' was not found.",
                $devicefile
            );
        }
        if ("inactive" === $array['state']) {
            throw new \OMV\ConstraintException(
                "Force-assemble the array before converting it to single-disk mode."
            );
        }
        if (!$this->isRaid1Level($array['level'])) {
            throw new \OMV\ConstraintException(
                "Only RAID 1 arrays can be converted to single-disk mode."
            );
        }
        if (2 !== intval($array['raid_devices']) ||
                1 !== intval($array['active_devices'])) {
            throw new \OMV\ConstraintException(
                "The array must be a degraded 2-disk RAID 1 with exactly one active member."
            );
        }
        if (intval($array['spare_devices']) > 0) {
            throw new \OMV\ConstraintException(
                "Remove the hot spare before converting the array to single-disk mode."
            );
        }
        if ("idle" !== $array['syncaction']) {
            throw new \OMV\ConstraintException(
                "Wait for the running sync/rebuild to finish before converting the array."
            );
        }
        return $array;
    }

    private function assertRecoverableArray($devicefile)
    {
        $array = $this->getArrayByDevice($devicefile);
        if (is_null($array)) {
            throw new \OMV\ConstraintException(
                "The MD array '%s' was not found.",
                $devicefile
            );
        }
        if ("inactive" === $array['state']) {
            throw new \OMV\ConstraintException(
                "Force-assemble the array before adding a member disk."
            );
        }
        if (!$this->isRaid1Level($array['level'])) {
            throw new \OMV\ConstraintException(
                "Only RAID 1 arrays can be recovered with this wizard."
            );
        }
        if (!in_array(intval($array['raid_devices']), [1, 2], true) ||
                1 !== intval($array['active_devices'])) {
            throw new \OMV\ConstraintException(
                "The array must be a RAID 1 with exactly one active member."
            );
        }
        if (intval($array['spare_devices']) > 0) {
            throw new \OMV\ConstraintException(
                "The array already has a hot spare member."
            );
        }
        if ("idle" !== $array['syncaction']) {
            throw new \OMV\ConstraintException(
                "Wait for the running sync/rebuild to finish before adding a member."
            );
        }
        return $array;
    }

    private function getHealthyMember(array $array)
    {
        $members = isset($array['memberdetails']) ?
            $array['memberdetails'] : [];
        foreach ($members as $member) {
            $devicefile = isset($member['devicefile']) ?
                $member['devicefile'] : null;
            $state = strtolower(isset($member['state']) ?
                $member['state'] : "");
            if (empty($devicefile)) {
                continue;
            }
            if ((false !== strpos($state, "active")) &&
                    (false === strpos($state, "faulty")) &&
                    $this->isBlockDevice($devicefile)) {
                return $devicefile;
            }
        }
        throw new \OMV\Exception(
            "Unable to identify the healthy member of the RAID 1 array."
        );
    }

    private function getRecoveryLayout(array $array)
    {
        $healthy = $this->getHealthyMember($array);
        $node = $this->getBlockNode($healthy);
        if (is_null($node)) {
            throw new \OMV\Exception(
                "Unable to inspect the healthy member '%s'.",
                $healthy
            );
        }
        $type = strtolower(isset($node['type']) ? $node['type'] : "");
        return [
            "layout" => ("part" === $type) ? "partition" : "disk",
            "healthy" => $healthy,
            "healthy_node" => $node,
            "healthy_parent" => $this->getParentDiskPath($healthy)
        ];
    }

    /* ---------------------------------------------------------------------
     * Task implementations
     * ------------------------------------------------------------------ */

    private function forceAssembleInternal($devicefile, $readOnly, $output)
    {
        $array = $this->assertInactiveArray($devicefile);
        $level = strtolower($array['level']);
        $members = $this->getPresentMemberPaths($array);
        if (empty($members)) {
            throw new \OMV\Exception(
                "No usable members were found for %s.",
                $devicefile
            );
        }
        $raidDevices = intval($array['raid_devices']);
        $missing = max(0, $raidDevices - count($members));
        if (!$readOnly && ($missing > 0)) {
            throw new \OMV\Exception(
                "A degraded array may only be assembled read-only. Reconnect all members before enabling writes."
            );
        }
        if (!$readOnly && !$this->isRaid1Level($level)) {
            throw new \OMV\Exception(
                "Only RAID 1 arrays may be assembled writable by this action."
            );
        }
        $this->createRecoveryBackup($array, $output, $members);
        $this->bgWrite($output, sprintf(
            "Assembling %s read-only from %s",
            $devicefile,
            implode(", ", $members)
        ));
        $this->bgWrite($output, sprintf(
            "Detected layout: %s, %d of %d members present.",
            strtoupper($level),
            count($members),
            $raidDevices
        ));
        if ($missing > 0) {
            $this->bgWrite($output, sprintf(
                "WARNING: %d member(s) are missing. The array is being started degraded and read-only.",
                $missing
            ));
        }
        if ("raid5" === $level || "raid6" === $level) {
            $this->bgWrite($output, "Parity data may be inconsistent while a member is missing. Do not write to a degraded parity array until the original member is reconnected or the array has been checked.");
        } elseif ("raid10" === $level) {
            $this->bgWrite($output, "RAID 10 recovery is conservative: at most copies-1 members may be missing. Verify the data before writing.");
        } elseif ("raid0" === $level) {
            $this->bgWrite($output, "RAID 0 has no redundancy. This assembly is only allowed because every member is present.");
        }
        $this->runBgCommand(
            sprintf(
                "mdadm --stop %s",
                escapeshellarg($devicefile)
            ),
            $output,
            "Stop inactive array node",
            true
        );
        $command = sprintf(
            "mdadm --assemble %s--readonly --run %s %s",
            ($missing > 0) ? "--force " : "",
            escapeshellarg($devicefile),
            implode(" ", array_map("escapeshellarg", $members))
        );
        $this->runBgCommand(
            $command,
            $output,
            "Assemble array read-only"
        );
        $assembled = $this->getArrayByDevice($devicefile);
        if (is_null($assembled) || "inactive" === $assembled['state']) {
            throw new \OMV\Exception(
                "The array '%s' is still inactive after assembly.",
                $devicefile
            );
        }
        $this->syncMdadmConf($output);
        $this->mountArray($devicefile, $output, true);
        $this->bgWrite($output, "Array assembled read-only. Verify the data before using Remount read-write.");
        $this->bgWrite($output, "Force-assemble completed successfully.");
    }

    private function remountReadWriteInternal($devicefile, $output)
    {
        $array = $this->getArrayByDevice($devicefile);
        if (is_null($array)) {
            throw new \OMV\Exception(
                "The MD array '%s' was not found.",
                $devicefile
            );
        }
        if ("inactive" === $array['state']) {
            throw new \OMV\Exception(
                "The array is inactive. Assemble it read-only before remounting it read-write."
            );
        }
        if (!$array['mounted']) {
            throw new \OMV\Exception(
                "The array is not mounted. Mount it read-only and verify the data first."
            );
        }
        if (!$array['readonly']) {
            $this->bgWrite($output, sprintf(
                "%s is already mounted read-write at %s.",
                $devicefile,
                $array['mountpoint']
            ));
            return;
        }
        $this->bgWrite($output, sprintf(
            "Making %s writable at %s",
            $devicefile,
            $array['mountpoint']
        ));
        if (intval($array['missing_devices']) > 0) {
            $this->bgWrite($output, sprintf(
                "WARNING: %d member(s) are missing. You are about to enable writes on a degraded %s array. Reconnect the missing member(s) and let mdadm rebuild as soon as possible.",
                intval($array['missing_devices']),
                strtoupper($array['level'])
            ));
        }
        $this->runBgCommand(
            sprintf(
                "mdadm --readwrite %s",
                escapeshellarg($devicefile)
            ),
            $output,
            "Switch the MD array to read-write",
            true
        );
        $this->remountFilesystem($array['mountpoint'], "rw", $output);
        $state = $this->getFilesystemState($devicefile);
        if (!$state['mounted'] || $state['readonly']) {
            throw new \OMV\Exception(
                "The filesystem is still read-only after the remount attempt."
            );
        }
        $this->bgWrite($output, sprintf(
            "%s is now mounted read-write at %s.",
            $devicefile,
            $state['mountpoint']
        ));
        $this->bgWrite($output, "Verify that the array contains the expected, up-to-date data before allowing clients to write to it.");
    }

    private function remountReadOnlyInternal($devicefile, $output)
    {
        $array = $this->getArrayByDevice($devicefile);
        if (is_null($array)) {
            throw new \OMV\Exception(
                "The MD array '%s' was not found.",
                $devicefile
            );
        }
        if ("inactive" === $array['state']) {
            throw new \OMV\Exception(
                "The array is inactive."
            );
        }
        if (!$array['mounted']) {
            throw new \OMV\Exception(
                "The array is not mounted."
            );
        }
        if ($array['readonly']) {
            $this->bgWrite($output, sprintf(
                "%s is already mounted read-only at %s.",
                $devicefile,
                $array['mountpoint']
            ));
            return;
        }
        $this->bgWrite($output, sprintf(
            "Remounting %s read-only at %s",
            $devicefile,
            $array['mountpoint']
        ));
        $this->remountFilesystem($array['mountpoint'], "ro", $output);
        $this->runBgCommand(
            sprintf(
                "mdadm --readonly %s",
                escapeshellarg($devicefile)
            ),
            $output,
            "Switch the MD array to read-only",
            true
        );
        $state = $this->getFilesystemState($devicefile);
        if (!$state['mounted'] || !$state['readonly']) {
            throw new \OMV\Exception(
                "The filesystem is still writable after the remount attempt."
            );
        }
        $this->bgWrite($output, sprintf(
            "%s is now mounted read-only at %s.",
            $devicefile,
            $state['mountpoint']
        ));
        $this->bgWrite($output, "OMV services that need to write to this filesystem may fail until the array is remounted read-write.");
    }

    private function removeFailedMembers($mdDevice, $output)
    {
        $detail = $this->getMdDetail($mdDevice);
        if (is_null($detail)) {
            return;
        }
        foreach ($detail['members'] as $member) {
            $state = strtolower(isset($member['state']) ?
                $member['state'] : "");
            $devicefile = isset($member['devicefile']) ?
                $member['devicefile'] : null;
            if (empty($devicefile)) {
                continue;
            }
            if ((false !== strpos($state, "faulty")) ||
                    (false !== strpos($state, "failed"))) {
                $this->runBgCommand(
                    sprintf(
                        "mdadm --manage %s --remove %s",
                        escapeshellarg($mdDevice),
                        escapeshellarg($devicefile)
                    ),
                    $output,
                    sprintf("Remove failed member %s", $devicefile),
                    true
                );
            }
        }
    }

    private function convertSingleDiskInternal($devicefile, $output)
    {
        $array = $this->assertConvertibleArray($devicefile);
        $this->createRecoveryBackup(
            $array,
            $output,
            $this->getPresentMemberPaths($array)
        );
        $this->removeFailedMembers($devicefile, $output);
        $this->bgWrite($output, sprintf(
            "Converting %s from %d to 1 device",
            $devicefile,
            $array['raid_devices']
        ));
        $this->runBgCommand(
            sprintf(
                "mdadm --grow %s --raid-devices=1 --force",
                escapeshellarg($devicefile)
            ),
            $output,
            "Shrink RAID 1 to a single device"
        );
        $detail = $this->getMdDetail($devicefile);
        if (is_null($detail) || 1 !== intval($detail['raid_devices'])) {
            throw new \OMV\Exception(
                "The array did not report a device count of 1 after --grow."
            );
        }
        $this->syncMdadmConf($output);
        $this->runInitramfs($output);
        $updated = $this->getArrayByDevice($devicefile);
        if (is_null($updated)) {
            throw new \OMV\Exception(
                "The array disappeared after the conversion."
            );
        }
        $this->bgWrite($output, sprintf(
            "%s is now a single-disk RAID 1. The remaining member is %s.",
            $devicefile,
            $this->getHealthyMember($updated)
        ));
    }

    private function addMemberInternal(
        $mdDevice,
        $diskDevice,
        $wipeDisk,
        $clonePartitions,
        $output
    ) {
        $array = $this->assertRecoverableArray($mdDevice);
        $this->assertCandidateSafe(
            $array,
            $diskDevice,
            $wipeDisk,
            $clonePartitions
        );
        $this->createRecoveryBackup(
            $array,
            $output,
            array_merge(
                [$diskDevice],
                $this->getPresentMemberPaths($array)
            )
        );
        $this->removeFailedMembers($mdDevice, $output);
        $layout = $this->getRecoveryLayout($array);
        $candidateNode = $this->getBlockNode($diskDevice);
        if (is_null($candidateNode)) {
            throw new \OMV\Exception(
                "Unable to inspect candidate disk '%s'.",
                $diskDevice
            );
        }
        $candidateType = strtolower(isset($candidateNode['type']) ?
            $candidateNode['type'] : "");
        $targetMember = $diskDevice;
        $canTryReAdd = false;
        if ("partition" === $layout['layout']) {
            if ("part" === $candidateType) {
                $canTryReAdd = true;
            } else {
                // Whole disk -> clone the healthy member's partition table.
                if (!$clonePartitions) {
                    throw new \OMV\Exception(
                        "The array uses partitions. Select a partition or enable partition cloning."
                    );
                }
                if ($wipeDisk) {
                    $this->wipeTarget($diskDevice, $output);
                }
                $this->clonePartitionTable(
                    $layout['healthy'],
                    $layout['healthy_parent'],
                    $diskDevice,
                    $output
                );
                $targetMember = $this->buildTargetPartitionPath(
                    $layout['healthy'],
                    $layout['healthy_parent'],
                    $diskDevice
                );
            }
        } else {
            if ("part" === $candidateType) {
                throw new \OMV\Exception(
                    "The array uses whole-disk members. Select a whole disk."
                );
            }
            $canTryReAdd = true;
        }
        if ($canTryReAdd &&
                (intval($array['raid_devices']) >= 2) &&
                $this->isReAddCandidate($array, $targetMember)) {
            if ($this->tryReAddMember(
                $mdDevice,
                $targetMember,
                $output
            )) {
                $this->finishMemberAdd(
                    $mdDevice,
                    $targetMember,
                    $output,
                    true
                );
                return;
            }
            if (!$wipeDisk) {
                throw new \OMV\Exception(
                    "The existing member metadata could not be re-added and wiping is disabled. Enable 'Wipe old superblock and partition table' or choose a blank disk."
                );
            }
        }
        if ($wipeDisk) {
            $this->wipeTarget($targetMember, $output);
        } elseif ($this->hasSignatures($targetMember)) {
            throw new \OMV\Exception(
                "The candidate still contains disk signatures. Enable wiping or choose a blank disk."
            );
        }
        $this->assertBlockDevice($targetMember);
        if ($this->isPathInUse($targetMember)) {
            throw new \OMV\Exception(
                "The target member '%s' became mounted or busy during recovery.",
                $targetMember
            );
        }
        if (1 === intval($array['raid_devices'])) {
            $this->runBgCommand(
                sprintf(
                    "mdadm --grow %s --raid-devices=2",
                    escapeshellarg($mdDevice)
                ),
                $output,
                "Grow the array back to two devices"
            );
            $grown = $this->getMdDetail($mdDevice);
            if (is_null($grown) || 2 !== intval($grown['raid_devices'])) {
                throw new \OMV\Exception(
                    "The array did not report a device count of 2 after --grow."
                );
            }
        }
        $this->runBgCommand(
            sprintf(
                "mdadm --manage %s --add %s",
                escapeshellarg($mdDevice),
                escapeshellarg($targetMember)
            ),
            $output,
            "Add the replacement member"
        );
        $this->finishMemberAdd(
            $mdDevice,
            $targetMember,
            $output,
            false
        );
    }

    private function finishMemberAdd(
        $mdDevice,
        $targetMember,
        $output,
        $wasReAdd
    ) {
        $updated = $this->getArrayByDevice($mdDevice);
        if (is_null($updated) || "inactive" === $updated['state']) {
            throw new \OMV\Exception(
                "The array is inactive after adding the new member."
            );
        }
        $this->syncMdadmConf($output);
        $this->runInitramfs($output);
        if ($wasReAdd) {
            $this->bgWrite($output, sprintf(
                "Member %s was re-added to %s without wiping it. A rebuild may be running; monitor progress in the datatable.",
                $targetMember,
                $mdDevice
            ));
            return;
        }
        $this->bgWrite($output, sprintf(
            "Member %s added to %s. The rebuild has started; monitor progress in the datatable.",
            $targetMember,
            $mdDevice
        ));
    }

    private function tryReAddMember($mdDevice, $member, $output)
    {
        $this->bgWrite($output, sprintf(
            "Trying a non-destructive mdadm --re-add of %s before any wipe.",
            $member
        ));
        $status = $this->runBgCommand(
            sprintf(
                "mdadm --manage %s --re-add %s",
                escapeshellarg($mdDevice),
                escapeshellarg($member)
            ),
            $output,
            "Re-add existing member",
            true
        );
        if (0 !== $status) {
            $this->bgWrite($output, "Re-add was not possible; the selected recovery path will be used.");
            return false;
        }
        $updated = $this->getArrayByDevice($mdDevice);
        if (is_null($updated) || "inactive" === $updated['state']) {
            $this->bgWrite($output, "Re-add returned success, but the array is not active.");
            return false;
        }
        $this->bgWrite($output, "Re-add succeeded. No wipe or partition clone was performed.");
        return true;
    }

    private function wipeTarget($devicefile, $output)
    {
        if ($this->isPathInUse($devicefile)) {
            throw new \OMV\Exception(
                "Refusing to wipe '%s' because it is mounted, swap or part of an MD array.",
                $devicefile
            );
        }
        $node = $this->getBlockNode($devicefile);
        $type = is_null($node) ? "" :
            strtolower(isset($node['type']) ? $node['type'] : "");
        $this->bgWrite($output, sprintf(
            "Wiping filesystem and MD signatures on %s",
            $devicefile
        ));
        $this->runBgCommand(
            sprintf("wipefs -a %s", escapeshellarg($devicefile)),
            $output,
            "wipefs"
        );
        $this->runBgCommand(
            sprintf(
                "mdadm --zero-superblock %s",
                escapeshellarg($devicefile)
            ),
            $output,
            "zero MD superblock",
            true
        );
        if ("disk" === $type) {
            $this->runBgCommand(
                sprintf("partprobe %s", escapeshellarg($devicefile)),
                $output,
                "refresh partition table",
                true
            );
        }
        $this->runBgCommand(
            "udevadm settle",
            $output,
            "wait for udev",
            true
        );
        $this->clearDeviceCache();
    }

    private function clonePartitionTable(
        $healthyMember,
        $healthyParent,
        $targetDisk,
        $output
    ) {
        if (empty($healthyParent)) {
            throw new \OMV\Exception(
                "Unable to determine the parent disk of the healthy member."
            );
        }
        $sourceNode = $this->getBlockNode($healthyParent);
        $targetNode = $this->getBlockNode($targetDisk);
        if (is_null($sourceNode) || is_null($targetNode)) {
            throw new \OMV\Exception(
                "Unable to inspect the source or target disk."
            );
        }
        if ("disk" !== strtolower($targetNode['type'])) {
            throw new \OMV\Exception(
                "Partition cloning requires a whole target disk."
            );
        }
        if (intval($targetNode['size']) < intval($sourceNode['size'])) {
            throw new \OMV\Exception(
                "The target disk '%s' is smaller than the healthy source disk '%s'.",
                $targetDisk,
                $healthyParent
            );
        }
        $this->bgWrite($output, sprintf(
            "Cloning GPT from %s to %s",
            $healthyParent,
            $targetDisk
        ));
        $this->runBgCommand(
            sprintf(
                "sgdisk -R %s %s",
                escapeshellarg($targetDisk),
                escapeshellarg($healthyParent)
            ),
            $output,
            "replicate partition table"
        );
        $this->runBgCommand(
            sprintf(
                "sgdisk -G %s",
                escapeshellarg($targetDisk)
            ),
            $output,
            "randomize partition GUIDs"
        );
        $this->runBgCommand(
            sprintf("partprobe %s", escapeshellarg($targetDisk)),
            $output,
            "refresh cloned partition table",
            true
        );
        $this->runBgCommand(
            "udevadm settle",
            $output,
            "wait for cloned partitions",
            true
        );
        $this->clearDeviceCache();
        $targetMember = $this->buildTargetPartitionPath(
            $healthyMember,
            $healthyParent,
            $targetDisk
        );
        if (!$this->isBlockDevice($targetMember)) {
            throw new \OMV\Exception(
                "The cloned partition '%s' did not appear.",
                $targetMember
            );
        }
        return $targetMember;
    }

    private function buildTargetPartitionPath(
        $healthyMember,
        $healthyParent,
        $targetDisk
    ) {
        if (empty($healthyParent)) {
            throw new \OMV\Exception(
                "Unable to determine the healthy member's parent disk."
            );
        }
        $suffix = substr($healthyMember, strlen($healthyParent));
        if (!preg_match('/(\d+)$/', $suffix, $matches)) {
            throw new \OMV\Exception(
                "Unable to determine the partition number of '%s'.",
                $healthyMember
            );
        }
        $number = $matches[1];
        if (preg_match('/\d$/', $targetDisk)) {
            return sprintf("%sp%s", $targetDisk, $number);
        }
        return sprintf("%s%s", $targetDisk, $number);
    }

    /* ---------------------------------------------------------------------
     * Recovery scan, analysis and restore
     * ------------------------------------------------------------------ */

    private function analyzeInternal(array $params, $output)
    {
        $mdDevice = (string) $params['md_device'];
        $diskDevice = isset($params['disk_device']) ?
            trim((string) $params['disk_device']) : "";
        $wipeDisk = !empty($params['wipe_disk']);
        $clonePartitions = !empty($params['clone_partitions']);

        $this->bgWrite($output, "MD rescue analysis (dry run)");
        $this->bgWrite($output, "No arrays, disks, mdadm.conf or initramfs will be changed.");
        $this->bgWrite($output, "");

        $array = $this->getArrayByDevice($mdDevice);
        if (is_null($array)) {
            $this->bgWrite($output, sprintf(
                "ERROR: %s was not found in /proc/mdstat.",
                $mdDevice
            ));
            $this->bgWrite($output, "Use the reconnect page to scan disks that are not currently assembled.");
            return;
        }
        $level = strtolower($array['level']);
        $this->bgWrite($output, sprintf("Array:       %s", $array['devicefile']));
        $this->bgWrite($output, sprintf("Level:       %s", strtoupper($level)));
        $this->bgWrite($output, sprintf("State:       %s", $array['statetext']));
        $this->bgWrite($output, sprintf("Layout:      %s", ("" !== $array['layout']) ? $array['layout'] : "default"));
        $this->bgWrite($output, sprintf("Members:     %d of %d present", intval($array['raid_devices']) - intval($array['missing_devices']), intval($array['raid_devices'])));
        $this->bgWrite($output, sprintf("Minimum:     %d member(s) for a safe read-only assembly", intval($array['minimum_members'])));
        $this->bgWrite($output, sprintf("UUID:        %s", ("" !== $array['uuid']) ? $array['uuid'] : "unknown"));
        $this->bgWrite($output, sprintf("Mounted:     %s%s", $array['mounted'] ? "yes" : "no", $array['mounted'] ? sprintf(" at %s (%s)", $array['mountpoint'], $array['readonly'] ? "read-only" : "read-write") : ""));
        foreach ($array['memberdetails'] as $member) {
            $devicefile = isset($member['devicefile']) ?
                $member['devicefile'] : "missing";
            $state = isset($member['state']) ?
                $member['state'] : "unknown";
            $slot = isset($member['slot']) ?
                sprintf(" slot %s", $member['slot']) : "";
            $this->bgWrite($output, sprintf(
                "  - %s (%s%s)",
                $devicefile,
                $state,
                $slot
            ));
        }
        $this->bgWrite($output, "");

        if ("inactive" === $array['state']) {
            $reason = $array['recovery_reason'];
            if ("" !== $reason) {
                $this->bgWrite($output, "BLOCKED: " . $reason);
                if ("raid0" === $level) {
                    $this->bgWrite($output, "RAID 0 data cannot be reconstructed from a subset of its members. Reconnect every original disk.");
                }
                return;
            }
            $present = $this->getPresentMemberPaths($array);
            $missing = max(
                0,
                intval($array['raid_devices']) - count($present)
            );
            $this->bgWrite($output, "Planned action: assemble the original array read-only");
            $this->bgWrite($output, "  1. Create a recovery backup under /var/lib/openmediavault-md-rescue/backups/.");
            $this->bgWrite($output, sprintf(
                "  2. mdadm --assemble %s--readonly --run %s %s",
                ($missing > 0) ? "--force " : "",
                $mdDevice,
                implode(" ", $present)
            ));
            $this->bgWrite($output, "  3. Synchronize /etc/mdadm/mdadm.conf.");
            $this->bgWrite($output, "  4. Mount the filesystem read-only.");
            $this->bgWrite($output, "");
            if ("raid0" === $level) {
                $this->bgWrite($output, "RAID 0 has no redundancy. All members are present, so a read-only assembly is allowed; write access is only safe after the data has been verified.");
            } elseif ("raid5" === $level || "raid6" === $level) {
                $this->bgWrite($output, "This is a degraded parity array. The filesystem is mounted read-only; do not write until the missing member is reconnected or the array has been checked.");
            } elseif ("raid10" === $level) {
                $this->bgWrite($output, "RAID 10 recovery is conservative. Verify the data before remounting read-write.");
            } else {
                $this->bgWrite($output, "Use Remount read-write only after verifying that the assembled member is current.");
            }
            if ("" !== $diskDevice) {
                $this->bgWrite($output, "");
                $this->bgWrite($output, "Candidate-disk analysis is only available after the array is active.");
            }
            $this->bgWrite($output, "");
            $this->bgWrite($output, "Analysis complete. No changes were made.");
            return;
        }

        if ($array['can_remount_ro']) {
            $this->bgWrite($output, "Protective option: remount read-only");
            $this->bgWrite($output, sprintf(
                "  mount -o remount,ro %s",
                $array['mountpoint']
            ));
            $this->bgWrite($output, "  mdadm --readonly " . $mdDevice);
            $this->bgWrite($output, "Use this if you want to inspect a degraded array without allowing writes.");
            $this->bgWrite($output, "");
        }
        if ($array['can_remount_rw']) {
            $this->bgWrite($output, "Planned action: remount read-write");
            $this->bgWrite($output, sprintf(
                "  mdadm --readwrite %s",
                $mdDevice
            ));
            $this->bgWrite($output, sprintf(
                "  mount -o remount,rw %s",
                $array['mountpoint']
            ));
            if (intval($array['missing_devices']) > 0) {
                $this->bgWrite($output, sprintf(
                    "WARNING: %d member(s) are missing. Writing to a degraded %s array is risky.",
                    intval($array['missing_devices']),
                    strtoupper($level)
                ));
            }
            $this->bgWrite($output, "");
        }
        if ($array['can_convert_single']) {
            $this->bgWrite($output, "Planned action: convert to a single-disk RAID 1");
            $this->bgWrite($output, "  1. Create a recovery backup under /var/lib/openmediavault-md-rescue/backups/.");
            $this->bgWrite($output, "  2. Remove failed members.");
            $this->bgWrite($output, sprintf(
                "  3. mdadm --grow %s --raid-devices=1 --force",
                $mdDevice
            ));
            $this->bgWrite($output, "  4. Synchronize mdadm.conf and rebuild the initramfs.");
            $this->bgWrite($output, "This permanently removes mirroring.");
            $this->bgWrite($output, "");
        }
        if ($array['can_add_member']) {
            $this->bgWrite($output, "Planned action: recover a RAID 1 member");
            $this->bgWrite($output, "The plugin first looks for matching MD metadata and tries mdadm --re-add before any wipe.");
            if ("" === $diskDevice) {
                $this->bgWrite($output, "Select a replacement disk to include the candidate-specific checks and commands.");
            }
            $this->bgWrite($output, "");
        }
        if (!$this->isRaid1Level($level) &&
                (intval($array['missing_devices']) > 0)) {
            $this->bgWrite($output, sprintf(
                "This active %s array is degraded. Reconnect the missing original member(s) and use the reconnect page; member replacement is only implemented for RAID 1.",
                strtoupper($level)
            ));
            $this->bgWrite($output, "");
        }
        if ("" === $diskDevice) {
            $this->bgWrite($output, "Analysis complete. No changes were made.");
            return;
        }
        if (!$array['can_add_member']) {
            $this->bgWrite($output, "Candidate-disk analysis is only available for an active RAID 1 that can accept one member.");
            $this->bgWrite($output, "");
            $this->bgWrite($output, "Analysis complete. No changes were made.");
            return;
        }
        $this->analyzeCandidate(
            $array,
            $diskDevice,
            $wipeDisk,
            $clonePartitions,
            $output
        );
        $this->bgWrite($output, "");
        $this->bgWrite($output, "Analysis complete. No changes were made.");
    }

    private function analyzeCandidate(
        array $array,
        $diskDevice,
        $wipeDisk,
        $clonePartitions,
        $output
    ) {
        $this->bgWrite($output, sprintf("Candidate:   %s", $diskDevice));
        try {
            $this->assertBlockDevice($diskDevice);
        } catch (\Throwable $e) {
            $this->bgWrite($output, "BLOCKED: " . $e->getMessage());
            return;
        }
        $node = $this->getBlockNode($diskDevice);
        if (!is_null($node)) {
            $this->bgWrite($output, sprintf(
                "Device:      %s, %s, filesystem type '%s'",
                strtolower(isset($node['type']) ? $node['type'] : "unknown"),
                $this->binarySize(intval(isset($node['size']) ? $node['size'] : 0)),
                ("" !== trim((string) (isset($node['fstype']) ? $node['fstype'] : ""))) ? $node['fstype'] : "none"
            ));
        }
        try {
            $this->assertCandidateSafe(
                $array,
                $diskDevice,
                $wipeDisk,
                $clonePartitions
            );
            $this->bgWrite($output, "Safety:      PASS");
        } catch (\Throwable $e) {
            $this->bgWrite($output, "Safety:      BLOCKED: " . $e->getMessage());
        }
        $reAdd = (intval($array['raid_devices']) >= 2) &&
            $this->isReAddCandidate($array, $diskDevice);
        $this->bgWrite($output, sprintf(
            "Re-add:      %s",
            $reAdd ? "matching MD metadata found" : "no matching MD metadata"
        ));
        if ((1 === intval($array['raid_devices'])) &&
                $this->hasSignatures($diskDevice) &&
                !$wipeDisk) {
            $this->bgWrite($output, "One-disk array: the candidate must be wiped before it can be added. Enable wiping.");
        }
        $this->bgWrite($output, sprintf(
            "Signatures:  %s",
            $this->hasNonMdSignatures($diskDevice) ?
                "filesystem or partition signatures present" :
                "no filesystem or partition signatures"
        ));
        $layout = null;
        try {
            $layout = $this->getRecoveryLayout($array);
        } catch (\Throwable $e) {
            $this->bgWrite($output, "Layout:      unable to inspect: " . $e->getMessage());
        }
        if (!is_null($layout)) {
            $this->bgWrite($output, sprintf(
                "Layout:      %s array, healthy member %s",
                $layout['layout'],
                $layout['healthy']
            ));
        }
        $this->bgWrite($output, "");
        $this->bgWrite($output, "Planned member recovery:");
        $this->bgWrite($output, "  1. Create a recovery backup of mdadm metadata and partition tables.");
        if ($reAdd) {
            $this->bgWrite($output, sprintf(
                "  2. mdadm --manage %s --re-add %s",
                $array['devicefile'],
                $diskDevice
            ));
            if ($wipeDisk) {
                $this->bgWrite($output, "     If re-add succeeds, no wipe is performed. If it fails, continue with the wipe path below.");
            } else {
                $this->bgWrite($output, "     If re-add fails, stop because wiping is disabled.");
            }
        } else {
            $this->bgWrite($output, "  2. No matching re-add metadata is available.");
        }
        if ($wipeDisk) {
            if (!is_null($layout) &&
                    ("partition" === $layout['layout']) &&
                    ("disk" === strtolower(isset($node['type']) ?
                        $node['type'] : "")) &&
                    $clonePartitions) {
                $this->bgWrite($output, "  3. Wipe the target disk, clone the healthy disk's GPT with sgdisk -R, and randomize GUIDs with sgdisk -G.");
            } else {
                $this->bgWrite($output, sprintf(
                    "  3. wipefs -a %s and mdadm --zero-superblock %s",
                    $diskDevice,
                    $diskDevice
                ));
            }
        } else {
            $this->bgWrite($output, "  3. Do not wipe the candidate.");
        }
        if (1 === intval($array['raid_devices'])) {
            $this->bgWrite($output, sprintf(
                "  4. mdadm --grow %s --raid-devices=2",
                $array['devicefile']
            ));
        }
        $this->bgWrite($output, sprintf(
            "  %d. mdadm --manage %s --add <replacement member>",
            (1 === intval($array['raid_devices'])) ? 5 : 4,
            $array['devicefile']
        ));
    }

    private function restoreArrayInternal($uuid, $output)
    {
        $scan = null;
        foreach ($this->scanRecoverableArrays() as $candidate) {
            if (0 === strcasecmp($candidate['uuid'], $uuid)) {
                $scan = $candidate;
                break;
            }
        }
        if (is_null($scan)) {
            throw new \OMV\Exception(
                "No MD metadata for UUID '%s' was found on the attached disks.",
                $uuid
            );
        }
        if ($scan['assembled']) {
            throw new \OMV\Exception(
                "The array is already active as %s.",
                $scan['devicefile']
            );
        }
        if (!$scan['can_restore']) {
            throw new \OMV\Exception(
                "The array cannot be restored safely: %s",
                $scan['reason']
            );
        }
        $members = [];
        foreach ($scan['members'] as $member) {
            $this->assertMemberAvailableForAssembly($member['devicefile']);
            $members[] = $member['devicefile'];
        }
        if (empty($members)) {
            throw new \OMV\Exception(
                "No usable member devices were detected for this array."
            );
        }
        $eventCounts = [];
        foreach ($scan['members'] as $member) {
            if (!is_null($member['events'])) {
                $eventCounts[] = intval($member['events']);
            }
        }
        if (count(array_unique($eventCounts)) > 1) {
            $this->bgWrite($output, "WARNING: member event counts differ. The array is assembled read-only; inspect the result before allowing writes.");
        }
        $preferred = $scan['preferred_devicefile'];
        if ("" === $preferred) {
            $inactive = $this->findInactiveArrayByUuid($scan['uuid']);
            if (!is_null($inactive)) {
                $preferred = $inactive['devicefile'];
            }
        }
        if (("" !== $preferred) && $this->isMdDevicePath($preferred)) {
            $existing = $this->getArrayByDevice($preferred);
            if (!is_null($existing)) {
                if (("inactive" !== $existing['state']) ||
                        (0 !== strcasecmp(
                            (string) $existing['uuid'],
                            (string) $scan['uuid']
                        ))) {
                    throw new \OMV\Exception(
                        "The preferred MD device '%s' is already in use.",
                        $preferred
                    );
                }
            }
        } else {
            $preferred = "";
        }
        $backupArray = [
            "devicefile" => $preferred,
            "uuid" => $scan['uuid'],
            "memberdetails" => array_map(function ($member) {
                return [
                    "devicefile" => $member['devicefile'],
                    "state" => isset($member['state']) ?
                        $member['state'] : "unknown"
                ];
            }, $scan['members'])
        ];
        $this->createRecoveryBackup(
            $backupArray,
            $output,
            array_merge($members, [$preferred])
        );
        $missing = max(
            0,
            intval($scan['raid_devices']) - intval($scan['available_devices'])
        );
        foreach ($this->getMdstatArrays() as $mdstatArray) {
            if (!$mdstatArray['inactive']) {
                continue;
            }
            $inactive = $this->buildArrayObject($mdstatArray);
            if (0 !== strcasecmp(
                (string) $inactive['uuid'],
                (string) $scan['uuid']
            )) {
                continue;
            }
            $this->runBgCommand(
                sprintf(
                    "mdadm --stop %s",
                    escapeshellarg($inactive['devicefile'])
                ),
                $output,
                "Stop the inactive array node",
                true
            );
        }
        $this->bgWrite($output, sprintf(
            "Restoring the original %s array %s read-only",
            strtoupper($scan['level']),
            $scan['uuid']
        ));
        if ($missing > 0) {
            $this->bgWrite($output, sprintf(
                "WARNING: %d member(s) are missing. The array will start degraded and read-only.",
                $missing
            ));
        }
        $command = "mdadm --assemble --readonly --run";
        if ($missing > 0) {
            $command .= " --force";
        }
        if ("" !== $preferred) {
            $command .= " " . escapeshellarg($preferred);
        } else {
            $command .= sprintf(
                " --uuid=%s",
                escapeshellarg($scan['uuid'])
            );
        }
        $command .= " " . implode(
            " ",
            array_map("escapeshellarg", $members)
        );
        $this->runBgCommand(
            $command,
            $output,
            "Assemble the original array read-only"
        );
        $assembled = $this->findAssembledArrayByUuid($scan['uuid']);
        if (is_null($assembled)) {
            throw new \OMV\Exception(
                "mdadm reported success, but the restored array was not found in /proc/mdstat."
            );
        }
        $this->syncMdadmConf($output);
        $this->mountArray(
            $assembled['devicefile'],
            $output,
            true,
            false
        );
        $this->runInitramfs($output);
        $this->bgWrite($output, sprintf(
            "Original array restored as %s and mounted read-only where possible.",
            $assembled['devicefile']
        ));
        $this->bgWrite($output, "Verify the data before using Remount read-write.");
        if ($missing > 0) {
            $this->bgWrite($output, "The array is degraded. Reconnect the missing member(s) and restore the full configuration as soon as possible.");
        }
    }

    private function scanRecoverableArrays()
    {
        $paths = [];
        $this->collectMdMemberPaths($this->getLsblkNodes(), $paths);
        $groups = [];
        foreach (array_keys($paths) as $path) {
            $examine = $this->getMdExamine($path);
            if (is_null($examine) ||
                    ("" === trim((string) $examine['uuid']))) {
                continue;
            }
            $uuid = strtolower(trim((string) $examine['uuid']));
            if (!array_key_exists($uuid, $groups)) {
                $groups[$uuid] = [
                    "uuid" => $examine['uuid'],
                    "level" => $examine['level'],
                    "raid_devices" => intval($examine['raid_devices']),
                    "name" => $examine['name'],
                    "layout" => $examine['layout'],
                    "members" => []
                ];
            }
            if (("" === $groups[$uuid]['level']) &&
                    ("" !== $examine['level'])) {
                $groups[$uuid]['level'] = $examine['level'];
            }
            if (intval($examine['raid_devices']) >
                    intval($groups[$uuid]['raid_devices'])) {
                $groups[$uuid]['raid_devices'] =
                    intval($examine['raid_devices']);
            }
            if (("" === $groups[$uuid]['layout']) &&
                    ("" !== $examine['layout'])) {
                $groups[$uuid]['layout'] = $examine['layout'];
            }
            $groups[$uuid]['members'][$path] = [
                "devicefile" => $path,
                "state" => $examine['state'],
                "slot" => $examine['slot'],
                "role" => $examine['device_role'],
                "events" => $examine['events']
            ];
        }
        $assembled = $this->getAssembledArrayUuids();
        $confDevices = $this->getMdadmConfArrayDevices();
        $result = [];
        foreach ($groups as $uuid => $group) {
            $members = array_values($group['members']);
            usort($members, function ($a, $b) {
                $slotA = is_null($a['slot']) ? PHP_INT_MAX : intval($a['slot']);
                $slotB = is_null($b['slot']) ? PHP_INT_MAX : intval($b['slot']);
                if ($slotA !== $slotB) {
                    return ($slotA < $slotB) ? -1 : 1;
                }
                return strnatcmp($a['devicefile'], $b['devicefile']);
            });
            $available = count($members);
            $raidDevices = intval($group['raid_devices']);
            $level = strtolower($group['level']);
            $minimum = $this->getMinimumMembers(
                $level,
                $raidDevices,
                $group['layout']
            );
            $assembledDevice = isset($assembled[$uuid]) ?
                $assembled[$uuid] : "";
            $reason = "";
            if ("" !== $assembledDevice) {
                $reason = "already active";
            } else {
                $reason = $this->getRecoveryReason(
                    $level,
                    $raidDevices,
                    $available,
                    $group['layout']
                );
            }
            if ("" === $reason) {
                $slotDevices = [];
                foreach ($members as $member) {
                    if (is_null($member['slot'])) {
                        continue;
                    }
                    $role = strtolower((string) $member['role']);
                    if (("" !== $role) &&
                            (false === strpos($role, "active"))) {
                        continue;
                    }
                    $slot = intval($member['slot']);
                    if (!isset($slotDevices[$slot])) {
                        $slotDevices[$slot] = [];
                    }
                    $slotDevices[$slot][] = $member['devicefile'];
                }
                $duplicates = [];
                foreach ($slotDevices as $slot => $slotMembers) {
                    if (count($slotMembers) > 1) {
                        $duplicates[] = $slot;
                    }
                }
                if (!empty($duplicates)) {
                    $reason = sprintf(
                        "duplicate member slot(s) %s detected; disconnect the stale disk before restoring.",
                        implode(", ", $duplicates)
                    );
                }
            }
            $result[] = [
                "uuid" => $group['uuid'],
                "name" => $group['name'],
                "level" => $level,
                "layout" => $group['layout'],
                "raid_devices" => $raidDevices,
                "available_devices" => $available,
                "missing_devices" => max(0, $raidDevices - $available),
                "minimum_members" => $minimum,
                "members" => $members,
                "assembled" => ("" !== $assembledDevice),
                "devicefile" => $assembledDevice,
                "preferred_devicefile" => isset($confDevices[$uuid]) ?
                    $confDevices[$uuid] : "",
                "can_restore" => ("" === $assembledDevice) &&
                    ("" === $reason),
                "reason" => $reason,
                "description" => sprintf(
                    "%s (%s, %d/%d members%s%s)",
                    $group['uuid'],
                    strtoupper(("" !== $level) ? $level : "unknown"),
                    $available,
                    $raidDevices,
                    ("" !== $reason) ? ", " . $reason : "",
                    ("" !== $assembledDevice) ?
                        ", " . $assembledDevice : ""
                )
            ];
        }
        usort($result, function ($a, $b) {
            return strnatcmp($a['description'], $b['description']);
        });
        return $result;
    }

    private function collectMdMemberPaths($nodes, array &$paths)
    {
        foreach ($nodes as $node) {
            $path = isset($node['path']) ? $node['path'] : null;
            $type = strtolower(isset($node['type']) ?
                $node['type'] : "");
            if (!empty($path) &&
                    in_array($type, ["disk", "part"], true) &&
                    !$this->isExcludedDevice($path, $type)) {
                $paths[$path] = true;
            }
            if (!empty($node['children'])) {
                $this->collectMdMemberPaths($node['children'], $paths);
            }
        }
    }

    private function getAssembledArrayUuids()
    {
        $result = [];
        $output = [];
        $exitStatus = $this->runProcess(
            "mdadm --detail --scan",
            $output,
            true
        );
        if (0 !== $exitStatus) {
            return $result;
        }
        foreach ($output as $line) {
            if (preg_match(
                '/^ARRAY\s+(\S+).*UUID=([^\s]+)/i',
                trim($line),
                $matches
            )) {
                $result[strtolower(trim($matches[2], "'\""))] =
                    $matches[1];
            }
        }
        return $result;
    }

    private function getMdadmConfArrayDevices()
    {
        $result = [];
        $lines = @file(self::MDADM_CONF, FILE_IGNORE_NEW_LINES);
        if (false === $lines) {
            return $result;
        }
        foreach ($lines as $line) {
            if (preg_match(
                '/^\s*ARRAY\s+(\S+).*UUID=([^\s]+)/i',
                $line,
                $matches
            )) {
                $result[strtolower(trim($matches[2], "'\""))] =
                    $matches[1];
            }
        }
        return $result;
    }

    private function findAssembledArrayByUuid($uuid)
    {
        foreach ($this->getMdstatArrays() as $array) {
            $detail = $this->getMdDetail($array['devicefile']);
            if (is_null($detail)) {
                continue;
            }
            if (0 === strcasecmp($detail['uuid'], $uuid)) {
                return $this->buildArrayObject($array);
            }
        }
        return null;
    }

    private function findInactiveArrayByUuid($uuid)
    {
        foreach ($this->getMdstatArrays() as $array) {
            if (!$array['inactive']) {
                continue;
            }
            $candidate = $this->buildArrayObject($array);
            if (0 === strcasecmp((string) $candidate['uuid'], $uuid)) {
                return $candidate;
            }
        }
        return null;
    }

    private function isMdDevicePath($path)
    {
        return (1 === preg_match(
            '/^\/dev\/md(?:\d+|\/[A-Za-z0-9._:-]+)$/',
            (string) $path
        ));
    }

    private function getActiveMdMemberPaths()
    {
        $result = [];
        foreach ($this->getMdstatArrays() as $array) {
            if ($array['inactive']) {
                continue;
            }
            foreach ($array['members'] as $member) {
                if (!empty($member['devicefile'])) {
                    $result[] = $this->canonicalPath(
                        $member['devicefile']
                    );
                }
            }
        }
        return array_values(array_unique($result));
    }

    private function assertMemberAvailableForAssembly($path)
    {
        if (!$this->isBlockDevice($path)) {
            throw new \OMV\Exception(
                "The member device '%s' does not exist.",
                $path
            );
        }
        $node = $this->getBlockNode($path);
        if (is_null($node)) {
            throw new \OMV\Exception(
                "Unable to inspect the member device '%s'.",
                $path
            );
        }
        if ($this->isNodeMounted($node)) {
            throw new \OMV\Exception(
                "The member device '%s' is mounted.",
                $path
            );
        }
        if ($this->isNodeInSet($node, $this->getSwapDevices())) {
            throw new \OMV\Exception(
                "The member device '%s' is used as swap.",
                $path
            );
        }
        if ($this->isNodeInSet($node, $this->getActiveMdMemberPaths())) {
            throw new \OMV\Exception(
                "The member device '%s' is already used by another active MD array.",
                $path
            );
        }
    }

    private function createRecoveryBackup(
        array $array,
        $output,
        array $extraDevices = []
    ) {
        $root = "/var/lib/openmediavault-md-rescue/backups";
        if (!is_dir($root) &&
                !@mkdir($root, 0700, true) &&
                !is_dir($root)) {
            throw new \OMV\Exception(
                "Unable to create the recovery backup directory '%s'.",
                $root
            );
        }
        $suffix = function_exists("random_bytes") ?
            bin2hex(random_bytes(3)) :
            substr(md5(uniqid("", true)), 0, 6);
        $dir = sprintf(
            "%s/%s-%s",
            $root,
            date("Ymd-His"),
            $suffix
        );
        if (!@mkdir($dir, 0700, true) && !is_dir($dir)) {
            throw new \OMV\Exception(
                "Unable to create the recovery backup directory '%s'.",
                $dir
            );
        }
        @chmod($dir, 0700);
        $this->bgWrite($output, sprintf(
            "Creating recovery backup in %s",
            $dir
        ));
        if (file_exists(self::MDADM_CONF)) {
            if (!@copy(self::MDADM_CONF, $dir . "/mdadm.conf")) {
                throw new \OMV\Exception(
                    "Failed to back up %s.",
                    self::MDADM_CONF
                );
            }
            @chmod($dir . "/mdadm.conf", 0600);
        } else {
            @file_put_contents(
                $dir . "/mdadm.conf",
                "mdadm.conf was not present.\n"
            );
        }
        if (file_exists("/etc/fstab")) {
            @copy("/etc/fstab", $dir . "/fstab");
            @chmod($dir . "/fstab", 0600);
        }
        $devicefile = isset($array['devicefile']) ?
            (string) $array['devicefile'] : "";
        @file_put_contents(
            $dir . "/README.txt",
            sprintf(
                "OpenMediaVault MD Rescue recovery backup\n\nCreated: %s\nArray UUID: %s\nArray device: %s\n\nThis directory contains mdadm metadata, mdadm.conf, fstab, mdstat and partition-table backups. Restore files manually if needed; the plugin does not restore them automatically.\n",
                date("Y-m-d H:i:s"),
                (isset($array['uuid']) ? $array['uuid'] : "unknown"),
                ("" !== $devicefile) ? $devicefile : "not active"
            )
        );
        $mdstat = @file_get_contents(self::MDSTAT_FILE);
        if (false !== $mdstat) {
            @file_put_contents($dir . "/mdstat.txt", $mdstat);
        }
        if ("" !== $devicefile) {
            $this->writeProcessOutput(
                $dir . "/mdadm-detail.txt",
                sprintf(
                    "mdadm --detail %s",
                    escapeshellarg($devicefile)
                ),
                $output
            );
        }
        $this->writeProcessOutput(
            $dir . "/mdadm-scan.txt",
            "mdadm --detail --scan",
            $output
        );
        $devices = [];
        $members = isset($array['memberdetails']) ?
            $array['memberdetails'] : [];
        foreach ($members as $member) {
            if (!empty($member['devicefile'])) {
                $devices[] = $member['devicefile'];
            }
        }
        foreach ($extraDevices as $device) {
            if (!empty($device)) {
                $devices[] = $device;
            }
        }
        $devices = array_values(array_unique($devices));
        foreach ($devices as $device) {
            if (!$this->isBlockDevice($device)) {
                continue;
            }
            $safeName = preg_replace(
                '/[^A-Za-z0-9._-]+/',
                '_',
                trim($device, "/")
            );
            $this->writeProcessOutput(
                sprintf(
                    "%s/mdadm-examine-%s.txt",
                    $dir,
                    $safeName
                ),
                sprintf(
                    "mdadm --examine %s",
                    escapeshellarg($device)
                ),
                $output
            );
        }
        $disks = [];
        foreach ($devices as $device) {
            $parent = $this->getParentDiskPath($device);
            if (empty($parent) || !$this->isBlockDevice($parent)) {
                continue;
            }
            if (preg_match('/^\/dev\/md(?:\d+|\/)/', $parent)) {
                continue;
            }
            $disks[$parent] = true;
        }
        foreach (array_keys($disks) as $disk) {
            $this->backupPartitionTable($disk, $dir, $output);
        }
        $this->bgWrite($output, sprintf(
            "Recovery backup written to %s",
            $dir
        ));
        return $dir;
    }

    private function writeProcessOutput($filename, $command, $output)
    {
        $lines = [];
        $exitStatus = $this->runProcess($command, $lines, true);
        if (0 !== $exitStatus) {
            $this->bgWrite($output, sprintf(
                "Warning: backup command failed: %s",
                $command
            ));
            return false;
        }
        $content = implode("\n", $lines);
        if ("" !== $content) {
            $content .= "\n";
        }
        if (false === @file_put_contents($filename, $content)) {
            throw new \OMV\Exception(
                "Failed to write the recovery backup file '%s'.",
                $filename
            );
        }
        @chmod($filename, 0600);
        return true;
    }

    private function backupPartitionTable($disk, $dir, $output)
    {
        $pttype = strtolower($this->getBlkidValue($disk, "PTTYPE"));
        if ("" === $pttype) {
            return;
        }
        $safeName = preg_replace(
            '/[^A-Za-z0-9._-]+/',
            '_',
            basename($disk)
        );
        if ("gpt" === $pttype) {
            $filename = sprintf(
                "%s/partition-table-%s.sgdisk",
                $dir,
                $safeName
            );
            $status = $this->runBgCommand(
                sprintf(
                    "sgdisk --backup=%s %s",
                    escapeshellarg($filename),
                    escapeshellarg($disk)
                ),
                $output,
                sprintf("Back up the GPT of %s", $disk),
                true
            );
            if (0 !== $status) {
                $this->bgWrite($output, sprintf(
                    "Warning: failed to back up the GPT of %s.",
                    $disk
                ));
            }
            return;
        }
        if (in_array($pttype, ["dos", "msdos"], true)) {
            $this->writeProcessOutput(
                sprintf(
                    "%s/partition-table-%s.sfdisk",
                    $dir,
                    $safeName
                ),
                sprintf(
                    "sfdisk --dump %s",
                    escapeshellarg($disk)
                ),
                $output
            );
        }
    }

    /* ---------------------------------------------------------------------
     * Candidate safety
     * ------------------------------------------------------------------ */

    private function assertCandidateSafe(
        array $array,
        $diskDevice,
        $wipeDisk,
        $clonePartitions
    ) {
        $node = $this->getBlockNode($diskDevice);
        if (is_null($node)) {
            throw new \OMV\ConstraintException(
                "The candidate disk '%s' was not found.",
                $diskDevice
            );
        }
        $type = strtolower(isset($node['type']) ? $node['type'] : "");
        if (!in_array($type, ["disk", "part"], true)) {
            throw new \OMV\ConstraintException(
                "The candidate must be a physical disk or partition."
            );
        }
        $parent = $this->getParentDiskPath($diskDevice);
        if ($this->isPathInUse($diskDevice)) {
            throw new \OMV\ConstraintException(
                "Refusing to use '%s': it is mounted, swap, or part of an MD array.",
                $diskDevice
            );
        }
        if (!empty($parent) && ($parent !== $diskDevice) &&
                $this->isPathInUse($parent)) {
            throw new \OMV\ConstraintException(
                "Refusing to use '%s': its parent disk is mounted or in use.",
                $diskDevice
            );
        }
        $layout = $this->getRecoveryLayout($array);
        if ($this->pathsEqual($diskDevice, $layout['healthy'])) {
            throw new \OMV\ConstraintException(
                "The healthy member cannot be used as the replacement disk."
            );
        }
        if (!empty($layout['healthy_parent']) &&
                $this->pathsEqual($parent, $layout['healthy_parent'])) {
            throw new \OMV\ConstraintException(
                "The replacement disk must not be the healthy member's disk."
            );
        }
        $healthyNode = $layout['healthy_node'];
        $candidateSize = intval(isset($node['size']) ? $node['size'] : 0);
        $healthySize = intval(isset($healthyNode['size']) ?
            $healthyNode['size'] : 0);
        if ("partition" === $layout['layout']) {
            if ("part" === $type) {
                if ($candidateSize < $healthySize) {
                    throw new \OMV\ConstraintException(
                        "The replacement partition is smaller than the healthy member."
                    );
                }
            } else {
                if (!$clonePartitions) {
                    throw new \OMV\ConstraintException(
                        "The array uses partitions. Enable partition cloning or select a partition."
                    );
                }
                if (!$wipeDisk) {
                    throw new \OMV\ConstraintException(
                        "Wiping must be enabled when cloning a partition table."
                    );
                }
                $sourceParent = $this->getBlockNode($layout['healthy_parent']);
                if (is_null($sourceParent) ||
                        $candidateSize < intval($sourceParent['size'])) {
                    throw new \OMV\ConstraintException(
                        "The replacement disk is too small to clone the healthy disk's partition table."
                    );
                }
            }
        } else {
            if ("part" === $type) {
                throw new \OMV\ConstraintException(
                    "The array uses whole-disk members. Select a whole disk."
                );
            }
            if ($clonePartitions) {
                throw new \OMV\ConstraintException(
                    "Partition cloning is only available for arrays that use partitions."
                );
            }
            if ($candidateSize < $healthySize) {
                throw new \OMV\ConstraintException(
                    "The replacement disk is smaller than the healthy member."
                );
            }
        }
        if (!$wipeDisk) {
            if ($this->hasNonMdSignatures($diskDevice)) {
                throw new \OMV\ConstraintException(
                    "The candidate disk contains filesystem or partition signatures. Enable wiping or choose an empty disk."
                );
            }
            if ($this->hasSignatures($diskDevice) &&
                    !$this->isReAddCandidate($array, $diskDevice)) {
                throw new \OMV\ConstraintException(
                    "The candidate disk contains MD metadata that does not belong to this array. Enable wiping or choose an empty disk."
                );
            }
        }
    }

    /* ---------------------------------------------------------------------
     * mdadm.conf, initramfs, mounts and command helpers
     * ------------------------------------------------------------------ */

    private function syncMdadmConf($output)
    {
        $this->bgWrite($output, "Synchronizing /etc/mdadm/mdadm.conf");
        if (!is_executable(self::MDADM_SYNC)) {
            throw new \OMV\Exception(
                "The mdadm.conf synchronization helper '%s' is not executable.",
                self::MDADM_SYNC
            );
        }
        $this->runBgCommand(
            escapeshellarg(self::MDADM_SYNC),
            $output,
            "Update mdadm.conf from active arrays"
        );
    }

    private function runInitramfs($output)
    {
        if ($this->commandExists("update-initramfs")) {
            $this->runBgCommand(
                "update-initramfs -u",
                $output,
                "Update initramfs"
            );
            return;
        }
        if ($this->commandExists("dracut")) {
            $kernel = php_uname("r");
            $this->runBgCommand(
                sprintf(
                    "dracut -f %s",
                    escapeshellarg(sprintf(
                        "/boot/initrd.img-%s",
                        $kernel
                    ))
                ),
                $output,
                "Rebuild dracut initramfs"
            );
            return;
        }
        throw new \OMV\Exception(
            "Neither update-initramfs nor dracut is available."
        );
    }

    private function mountArray(
        $devicefile,
        $output,
        $readOnly = false,
        $required = true
    ) {
        $hasFilesystem = false;
        $fs = null;
        try {
            $fs = new \OMV\System\Filesystem\Filesystem($devicefile);
            $hasFilesystem = $fs->exists();
            if ($fs->isMounted()) {
                $state = $this->getFilesystemState($devicefile);
                if ($readOnly && !$state['readonly']) {
                    $this->remountFilesystem(
                        $state['mountpoint'],
                        "ro",
                        $output
                    );
                    $state = $this->getFilesystemState($devicefile);
                }
                $this->bgWrite($output, sprintf(
                    "%s is mounted at %s (%s).",
                    $devicefile,
                    $state['mountpoint'],
                    $state['readonly'] ? "read-only" : "read-write"
                ));
                if ($readOnly && !$state['readonly']) {
                    $this->mountFailure(
                        $output,
                        $required,
                        "The filesystem could not be remounted read-only."
                    );
                }
                return;
            }
        } catch (\Throwable $e) {
            $this->bgWrite($output, sprintf(
                "Filesystem probe for %s failed: %s",
                $devicefile,
                $e->getMessage()
            ));
        }
        $target = $this->getFstabMountPoint($devicefile);
        if ($hasFilesystem) {
            try {
                $fs->mount($readOnly ? ["ro"] : "", $target);
            } catch (\Throwable $e) {
                $this->bgWrite($output, sprintf(
                    "Automatic mount failed: %s",
                    $e->getMessage()
                ));
            }
        }
        if (!$readOnly) {
            $this->runBgCommand(
                "mount -a",
                $output,
                "Mount filesystems",
                true
            );
            if ($hasFilesystem) {
                try {
                    $fs->mount();
                } catch (\Throwable $e) {
                    $this->bgWrite($output, sprintf(
                        "Retry mount failed: %s",
                        $e->getMessage()
                    ));
                }
            }
        } else {
            $state = $this->getFilesystemState($devicefile);
            if (!$state['mounted'] && $hasFilesystem) {
                $mountTarget = ("" !== $target) ?
                    $target : $devicefile;
                $this->runBgCommand(
                    sprintf(
                        "mount -o ro %s",
                        escapeshellarg($mountTarget)
                    ),
                    $output,
                    "Mount filesystem read-only",
                    true
                );
            }
        }
        $state = $this->getFilesystemState($devicefile);
        if ($state['mounted']) {
            if ($readOnly && !$state['readonly']) {
                $this->remountFilesystem(
                    $state['mountpoint'],
                    "ro",
                    $output
                );
                $state = $this->getFilesystemState($devicefile);
            }
            if ($readOnly && !$state['readonly']) {
                $this->mountFailure(
                    $output,
                    $required,
                    "The filesystem is mounted read-write and could not be remounted read-only."
                );
                return;
            }
            $this->bgWrite($output, sprintf(
                "%s mounted at %s (%s).",
                $devicefile,
                $state['mountpoint'],
                $state['readonly'] ? "read-only" : "read-write"
            ));
            return;
        }
        if (!$hasFilesystem) {
            $this->bgWrite($output, sprintf(
                "No filesystem detected on %s; skipping mount.",
                $devicefile
            ));
            return;
        }
        $this->mountFailure(
            $output,
            $required,
            sprintf(
                "The array is active but its filesystem could not be mounted%s.",
                $readOnly ? " read-only" : ""
            )
        );
    }

    private function getFstabMountPoint($devicefile)
    {
        $uuid = "";
        try {
            $fs = new \OMV\System\Filesystem\Filesystem($devicefile);
            if ($fs->exists()) {
                $uuid = strtolower(trim((string) $fs->getUuid()));
            }
        } catch (\Throwable $e) {
            // The UUID is optional; fall back to the device path below.
        }
        $lines = @file("/etc/fstab", FILE_IGNORE_NEW_LINES);
        if (false === $lines) {
            return "";
        }
        foreach ($lines as $line) {
            $line = trim($line);
            if (("" === $line) || ("#" === $line[0])) {
                continue;
            }
            $parts = preg_split('/\s+/', $line);
            if (count($parts) < 4) {
                continue;
            }
            $source = trim($parts[0]);
            $target = trim($parts[1]);
            if (($source === $devicefile) ||
                    (("" !== $uuid) &&
                     (0 === strcasecmp(
                         $source,
                         sprintf("UUID=%s", $uuid)
                     ))) ||
                    (("" !== $uuid) &&
                     ($source === sprintf(
                         "/dev/disk/by-uuid/%s",
                         $uuid
                     )))) {
                return $target;
            }
        }
        return "";
    }

    private function remountFilesystem($mountpoint, $mode, $output)
    {
        if (empty($mountpoint)) {
            throw new \OMV\Exception(
                "The filesystem mount point is unknown."
            );
        }
        $this->runBgCommand(
            sprintf(
                "mount -o remount,%s %s",
                $mode,
                escapeshellarg($mountpoint)
            ),
            $output,
            sprintf("Remount filesystem %s", $mode),
            true
        );
    }

    private function mountFailure($output, $required, $message)
    {
        if ($required) {
            throw new \OMV\Exception($message);
        }
        $this->bgWrite($output, "WARNING: " . $message);
        $this->bgWrite($output, "The array remains assembled; mount it manually after checking the task output.");
    }

    private function commandExists($command)
    {
        $output = [];
        $exitStatus = $this->runProcess(
            sprintf("command -v %s", escapeshellarg($command)),
            $output,
            true
        );
        return (0 === $exitStatus);
    }

    private function runProcess($command, &$output = null, $quiet = false)
    {
        $output = [];
        $exitStatus = -1;
        try {
            $cmd = new \OMV\System\Process($command);
            $cmd->setRedirect2to1();
            if ($quiet) {
                $cmd->setQuiet(true);
            }
            $cmd->execute($output, $exitStatus);
        } catch (\Throwable $e) {
            if (!$quiet) {
                throw $e;
            }
        }
        return $exitStatus;
    }

    private function runBgCommand(
        $command,
        $outputFilename,
        $description,
        $allowFailure = false
    ) {
        $this->bgWrite($outputFilename, sprintf("==> %s", $description));
        $lines = [];
        $exitStatus = $this->exec(
            sprintf("%s 2>&1", $command),
            $lines,
            $outputFilename
        );
        if ((0 !== $exitStatus) && (!$allowFailure)) {
            throw new \OMV\Exception(
                "%s failed with exit code %d. See the task output for details.",
                $description,
                $exitStatus
            );
        }
        return $exitStatus;
    }

    private function bgWrite($filename, $message)
    {
        if (is_string($filename) && ("" !== $filename)) {
            @file_put_contents(
                $filename,
                rtrim($message) . "\n",
                FILE_APPEND
            );
        }
    }

    /* ---------------------------------------------------------------------
     * lsblk and device information
     * ------------------------------------------------------------------ */

    private function getLsblkNodes()
    {
        $output = [];
        $exitStatus = $this->runProcess(
            "lsblk -J -b -o NAME,PATH,TYPE,MOUNTPOINT,FSTYPE,SIZE,PKNAME,MODEL,SERIAL,ROTA",
            $output,
            false
        );
        if (0 !== $exitStatus) {
            throw new \OMV\Exception(
                "Failed to enumerate block devices with lsblk."
            );
        }
        $json = json_decode(implode("\n", $output), true);
        if (!is_array($json) || !isset($json['blockdevices'])) {
            throw new \OMV\Exception(
                "Unable to parse lsblk JSON output."
            );
        }
        return $this->normalizeLsblkNodes($json['blockdevices'], null);
    }

    private function normalizeLsblkNodes($nodes, $parentPath)
    {
        $result = [];
        foreach ($nodes as $node) {
            $path = null;
            if (isset($node['path']) && !empty($node['path'])) {
                $path = $node['path'];
            } elseif (isset($node['name']) && !empty($node['name'])) {
                $path = "/dev/" . $node['name'];
            }
            $node['path'] = $path;
            $node['parentpath'] = $parentPath;
            $children = [];
            if (isset($node['children']) && is_array($node['children'])) {
                $children = $this->normalizeLsblkNodes(
                    $node['children'],
                    $path
                );
            }
            $node['children'] = $children;
            $result[] = $node;
        }
        return $result;
    }

    private function getBlockNode($path)
    {
        return $this->findLsblkNode($this->getLsblkNodes(), $path);
    }

    private function findLsblkNode($nodes, $path)
    {
        $target = $this->canonicalPath($path);
        foreach ($nodes as $node) {
            $nodePath = isset($node['path']) ? $node['path'] : null;
            if (!empty($nodePath) &&
                    ($nodePath === $path ||
                     $this->canonicalPath($nodePath) === $target)) {
                return $node;
            }
            if (!empty($node['children'])) {
                $found = $this->findLsblkNode($node['children'], $path);
                if (!is_null($found)) {
                    return $found;
                }
            }
        }
        return null;
    }

    private function collectCandidateDisks($nodes, $parentPath, array &$result)
    {
        foreach ($nodes as $node) {
            $path = isset($node['path']) ? $node['path'] : null;
            $type = strtolower(isset($node['type']) ? $node['type'] : "");
            if (!empty($path) && in_array($type, ["disk", "part"], true)) {
                if (!$this->isExcludedDevice($path, $type) &&
                        !$this->isPathInUse($path)) {
                    $result[] = $this->makeCandidateObject(
                        $node,
                        $parentPath
                    );
                }
            }
            if (!empty($node['children'])) {
                $this->collectCandidateDisks(
                    $node['children'],
                    $path ?: $parentPath,
                    $result
                );
            }
        }
    }

    private function isExcludedDevice($path, $type)
    {
        if ("rom" === $type) {
            return true;
        }
        foreach ([
            "/dev/md",
            "/dev/loop",
            "/dev/ram",
            "/dev/zram",
            "/dev/sr",
            "/dev/dm-",
            "/dev/mapper/"
        ] as $prefix) {
            if (0 === strpos($path, $prefix)) {
                return true;
            }
        }
        return false;
    }

    private function makeCandidateObject(array $node, $parentPath)
    {
        $path = $node['path'];
        $type = strtolower(isset($node['type']) ? $node['type'] : "");
        $size = intval(isset($node['size']) ? $node['size'] : 0);
        $model = trim(isset($node['model']) ?
            (string) $node['model'] : "");
        $serial = trim(isset($node['serial']) ?
            (string) $node['serial'] : "");
        $fstype = trim(isset($node['fstype']) ?
            (string) $node['fstype'] : "");
        $parentNode = empty($parentPath) ?
            null : $this->getBlockNode($parentPath);
        if ("part" === $type && !is_null($parentNode)) {
            $model = trim(isset($parentNode['model']) ?
                (string) $parentNode['model'] : $model);
            $serial = trim(isset($parentNode['serial']) ?
                (string) $parentNode['serial'] : $serial);
        }
        $label = ("part" === $type) ? "partition" : "disk";
        $description = sprintf(
            "%s (%s, %s%s)",
            $path,
            ("" !== $model) ? $model : $label,
            $this->binarySize($size),
            ("" !== $serial) ? ", " . $serial : ""
        );
        $rota = false;
        if (isset($node['rota'])) {
            $rota = filter_var($node['rota'], FILTER_VALIDATE_BOOLEAN);
        }
        return [
            "name" => isset($node['name']) ? $node['name'] : basename($path),
            "devicefile" => $path,
            "type" => $type,
            "parent" => $parentPath,
            "size" => $size,
            "sizehuman" => $this->binarySize($size),
            "model" => $model,
            "serial" => $serial,
            "rota" => $rota,
            "fstype" => $fstype,
            "has_signatures" => $this->hasSignatures($path),
            "mounted" => false,
            "active_member" => false,
            "description" => $description
        ];
    }

    private function getParentDiskPath($path)
    {
        $node = $this->getBlockNode($path);
        if (!is_null($node)) {
            if (!empty($node['pkname'])) {
                return "/dev/" . $node['pkname'];
            }
            $type = strtolower(isset($node['type']) ? $node['type'] : "");
            if ("disk" === $type) {
                return $path;
            }
        }
        if (preg_match('/^(.*?)(p?\d+)$/', $path, $matches)) {
            return $matches[1];
        }
        return $path;
    }

    private function isPathInUse($path)
    {
        $node = $this->getBlockNode($path);
        if (is_null($node)) {
            return true;
        }
        $mdMembers = $this->getKernelMdMemberPaths();
        $swapDevices = $this->getSwapDevices();
        if ($this->isNodeMounted($node) ||
                $this->isNodeInSet($node, $mdMembers) ||
                $this->isNodeInSet($node, $swapDevices)) {
            return true;
        }
        $type = strtolower(isset($node['type']) ? $node['type'] : "");
        if ("part" === $type) {
            $parent = $this->getParentDiskPath($path);
            if (!empty($parent) && ($parent !== $path)) {
                $parentNode = $this->getBlockNode($parent);
                if (!is_null($parentNode) &&
                        ($this->isNodeMounted($parentNode) ||
                         $this->isNodeInSet($parentNode, $mdMembers) ||
                         $this->isNodeInSet($parentNode, $swapDevices))) {
                    return true;
                }
            }
        }
        return false;
    }

    private function isNodeMounted(array $node)
    {
        $mountpoint = isset($node['mountpoint']) ?
            $node['mountpoint'] : null;
        if (is_array($mountpoint) && !empty($mountpoint)) {
            return true;
        }
        if (is_string($mountpoint) && ("" !== $mountpoint)) {
            return true;
        }
        if (!empty($node['children'])) {
            foreach ($node['children'] as $child) {
                if ($this->isNodeMounted($child)) {
                    return true;
                }
            }
        }
        return false;
    }

    private function isNodeInSet(array $node, array $set)
    {
        $path = isset($node['path']) ? $node['path'] : null;
        if (!empty($path) &&
                in_array($this->canonicalPath($path), $set, true)) {
            return true;
        }
        if (!empty($node['children'])) {
            foreach ($node['children'] as $child) {
                if ($this->isNodeInSet($child, $set)) {
                    return true;
                }
            }
        }
        return false;
    }

    private function getKernelMdMemberPaths()
    {
        $result = [];
        foreach ($this->getMdstatArrays() as $array) {
            foreach ($array['members'] as $member) {
                if (!empty($member['devicefile'])) {
                    $result[] = $this->canonicalPath(
                        $member['devicefile']
                    );
                }
            }
        }
        return array_values(array_unique($result));
    }

    private function getSwapDevices()
    {
        $result = [];
        $lines = @file("/proc/swaps", FILE_IGNORE_NEW_LINES);
        if (false === $lines) {
            return $result;
        }
        foreach ($lines as $index => $line) {
            if (0 === $index) {
                continue;
            }
            $parts = preg_split('/\s+/', trim($line));
            if (!empty($parts[0])) {
                $result[] = $this->canonicalPath($parts[0]);
            }
        }
        return array_values(array_unique($result));
    }

    private function getBlkidValue($path, $tag)
    {
        $output = [];
        $exitStatus = $this->runProcess(
            sprintf(
                "blkid -p -o value -s %s %s",
                escapeshellarg($tag),
                escapeshellarg($path)
            ),
            $output,
            true
        );
        if (0 !== $exitStatus) {
            return "";
        }
        return trim(implode("", $output));
    }

    private function hasSignatures($path)
    {
        $node = $this->getBlockNode($path);
        if (is_null($node)) {
            return true;
        }
        if (!empty($node['fstype'])) {
            return true;
        }
        if (!empty($node['children'])) {
            return true;
        }
        if ("" !== $this->getBlkidValue($path, "PTTYPE")) {
            return true;
        }
        if ("" !== $this->getBlkidValue($path, "TYPE")) {
            return true;
        }
        return !is_null($this->getMdExamine($path));
    }

    private function hasNonMdSignatures($path)
    {
        $node = $this->getBlockNode($path);
        if (is_null($node)) {
            return true;
        }
        $fstype = strtolower(trim(isset($node['fstype']) ?
            (string) $node['fstype'] : ""));
        if ("" !== $fstype && !in_array(
            $fstype,
            ["linux_raid_member", "ddf_raid_member", "isw_raid_member"],
            true
        )) {
            return true;
        }
        if (!empty($node['children'])) {
            return true;
        }
        if ("" !== $this->getBlkidValue($path, "PTTYPE")) {
            return true;
        }
        $type = strtolower($this->getBlkidValue($path, "TYPE"));
        if ("" !== $type && !in_array(
            $type,
            ["linux_raid_member", "ddf_raid_member", "isw_raid_member"],
            true
        )) {
            return true;
        }
        return false;
    }

    private function isReAddCandidate(array $array, $path)
    {
        if (!$this->isBlockDevice($path)) {
            return false;
        }
        $examine = $this->getMdExamine($path);
        if (is_null($examine)) {
            return false;
        }
        $arrayUuid = strtolower(trim((string) $array['uuid']));
        $memberUuid = strtolower(trim((string) $examine['uuid']));
        if (("" === $arrayUuid) || ("" === $memberUuid) ||
                ($arrayUuid !== $memberUuid)) {
            return false;
        }
        return $this->isRaid1Level($examine['level']);
    }

    private function canonicalPath($path)
    {
        if (empty($path)) {
            return "";
        }
        $real = @realpath($path);
        return (false === $real) ? $path : $real;
    }

    private function pathsEqual($a, $b)
    {
        if (empty($a) || empty($b)) {
            return false;
        }
        return $this->canonicalPath($a) === $this->canonicalPath($b);
    }

    private function clearDeviceCache()
    {
        // Intentionally empty placeholder: lsblk is queried on demand so
        // there is no long-lived cache to invalidate.
    }

    private function normalizeBooleanParams(array &$params, array $keys)
    {
        foreach ($keys as $key) {
            if (array_key_exists($key, $params) &&
                    is_string($params[$key])) {
                $params[$key] = filter_var(
                    $params[$key],
                    FILTER_VALIDATE_BOOLEAN
                );
            }
        }
    }

    private function binarySize($size)
    {
        if (function_exists("binary_format")) {
            return binary_format($size);
        }
        return sprintf("%d B", intval($size));
    }
}
