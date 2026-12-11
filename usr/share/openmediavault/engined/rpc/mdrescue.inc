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
        $this->registerMethod("forceAssemble");
        $this->registerMethod("convertSingleDisk");
        $this->registerMethod("addMember");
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
     * Force-assemble an inactive array and mount its filesystem.
     */
    public function forceAssemble($params, $context)
    {
        $this->validateMethodContext($context, [
            "role" => OMV_ROLE_ADMINISTRATOR
        ]);
        $this->validateMethodParams($params, "rpc.mdrescue.forceassemble");
        $devicefile = $params['devicefile'];
        $this->assertMdDevice($devicefile);
        $this->assertInactiveArray($devicefile);

        return $this->execBgProc(function (
            $bgStatusFilename,
            $bgOutputFilename
        ) use ($devicefile) {
            $this->forceAssembleInternal($devicefile, $bgOutputFilename);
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
                $detail['uuid'] = trim($m[1]);
            } elseif (preg_match('/^\s*Name\s*:\s*(.+)$/', $line, $m)) {
                $detail['name'] = trim($m[1]);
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
            "name" => ""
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
                    $detail['uuid'] = $value;
                    break;
                case "Name":
                    $detail['name'] = $value;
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
        if (is_null($raidDevices)) {
            $raidDevices = count($array['members']);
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
        $canForce = $array['inactive'] &&
            $this->isRaid1Level($level) &&
            (count($members) > 0);
        $canConvert = (!$array['inactive']) &&
            $this->isRaid1Level($level) &&
            (2 === intval($raidDevices)) &&
            (1 === intval($activeDevices)) &&
            (0 === $spareDevices) &&
            ("idle" === $syncaction);
        $canAdd = (!$array['inactive']) &&
            $this->isRaid1Level($level) &&
            in_array(intval($raidDevices), [1, 2], true) &&
            (1 === intval($activeDevices)) &&
            (0 === $spareDevices) &&
            ("idle" === $syncaction);
        return [
            "name" => $array['name'],
            "devicefile" => $devicefile,
            "level" => $level,
            "state" => $state,
            "statetext" => $statetext,
            "active_devices" => intval($activeDevices),
            "total_devices" => intval($raidDevices),
            "raid_devices" => intval($raidDevices),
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
            "filesystem" => $fsState['type'],
            "can_force_assemble" => $canForce,
            "can_convert_single" => $canConvert,
            "can_add_member" => $canAdd,
            "description" => sprintf(
                "%s (%s, %s, %d/%d)",
                $devicefile,
                strtoupper($level),
                $state,
                intval($activeDevices),
                intval($raidDevices)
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

    private function getFilesystemState($devicefile)
    {
        $result = [
            "mounted" => false,
            "mountpoint" => "",
            "type" => ""
        ];
        try {
            $fs = new \OMV\System\Filesystem\Filesystem($devicefile);
            if (!$fs->exists()) {
                return $result;
            }
            $result['mounted'] = $fs->isMounted();
            $result['mountpoint'] = $fs->isMounted() ?
                $fs->getMountPoint() : "";
            $result['type'] = $fs->getType();
        } catch (\Throwable $e) {
            // Inactive arrays have no block device or filesystem probe.
        }
        return $result;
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
        if (!$this->isRaid1Level($array['level'])) {
            throw new \OMV\ConstraintException(
                "Only inactive RAID 1 arrays can be force-assembled."
            );
        }
        if (empty($array['memberdetails'])) {
            throw new \OMV\ConstraintException(
                "The inactive array has no detected member devices."
            );
        }
        return $array;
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

    private function forceAssembleInternal($devicefile, $output)
    {
        $array = $this->assertInactiveArray($devicefile);
        $members = [];
        foreach ($array['memberdetails'] as $member) {
            $path = isset($member['devicefile']) ?
                $member['devicefile'] : null;
            if (!empty($path) && $this->isBlockDevice($path)) {
                $members[] = $path;
            }
        }
        if (empty($members)) {
            throw new \OMV\Exception(
                "No usable members were found for %s.",
                $devicefile
            );
        }
        $this->bgWrite($output, sprintf(
            "Force-assembling %s from %s",
            $devicefile,
            implode(", ", $members)
        ));
        $this->runBgCommand(
            sprintf(
                "mdadm --stop %s",
                escapeshellarg($devicefile)
            ),
            $output,
            "Stop inactive array node",
            true
        );
        $this->runBgCommand(
            sprintf(
                "mdadm --assemble --force --run %s %s",
                escapeshellarg($devicefile),
                implode(" ", array_map("escapeshellarg", $members))
            ),
            $output,
            "Force-assemble array"
        );
        $assembled = $this->getArrayByDevice($devicefile);
        if (is_null($assembled) || "inactive" === $assembled['state']) {
            throw new \OMV\Exception(
                "The array '%s' is still inactive after assembly.",
                $devicefile
            );
        }
        $this->syncMdadmConf($output);
        $this->mountArray($devicefile, $output);
        $this->bgWrite($output, "Force-assemble completed successfully.");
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
        if ("partition" === $layout['layout']) {
            if ("part" === $candidateType) {
                if ($wipeDisk) {
                    $this->wipeTarget($diskDevice, $output);
                }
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
                if ($wipeDisk) {
                    $this->wipeTarget($targetMember, $output);
                }
            }
        } else {
            if ("part" === $candidateType) {
                throw new \OMV\Exception(
                    "The array uses whole-disk members. Select a whole disk."
                );
            }
            if ($wipeDisk) {
                $this->wipeTarget($diskDevice, $output);
            }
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
        $updated = $this->getArrayByDevice($mdDevice);
        if (is_null($updated) || "inactive" === $updated['state']) {
            throw new \OMV\Exception(
                "The array is inactive after adding the new member."
            );
        }
        $this->syncMdadmConf($output);
        $this->runInitramfs($output);
        $this->bgWrite($output, sprintf(
            "Member %s added to %s. The rebuild has started; monitor progress in the datatable.",
            $targetMember,
            $mdDevice
        ));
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
        if (!$wipeDisk && $this->hasSignatures($diskDevice)) {
            throw new \OMV\ConstraintException(
                "The candidate disk contains filesystem or partition signatures. Enable wiping or choose an empty disk."
            );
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

    private function mountArray($devicefile, $output)
    {
        $hasFilesystem = false;
        try {
            $fs = new \OMV\System\Filesystem\Filesystem($devicefile);
            $hasFilesystem = $fs->exists();
            if ($fs->isMounted()) {
                $this->bgWrite($output, sprintf(
                    "%s is already mounted at %s.",
                    $devicefile,
                    $fs->getMountPoint()
                ));
                return;
            }
        } catch (\Throwable $e) {
            $this->bgWrite($output, sprintf(
                "Filesystem probe for %s failed: %s",
                $devicefile,
                $e->getMessage()
            ));
        }
        $this->runBgCommand(
            "mount -a",
            $output,
            "Mount filesystems",
            true
        );
        try {
            $fs = new \OMV\System\Filesystem\Filesystem($devicefile);
            if ($fs->isMounted()) {
                $this->bgWrite($output, sprintf(
                    "%s mounted at %s.",
                    $devicefile,
                    $fs->getMountPoint()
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
            $fs->mount();
        } catch (\Throwable $e) {
            $this->bgWrite($output, sprintf(
                "Automatic mount failed: %s",
                $e->getMessage()
            ));
        }
        try {
            $fs = new \OMV\System\Filesystem\Filesystem($devicefile);
            if (!$fs->isMounted()) {
                throw new \OMV\Exception(
                    "The array is active but its filesystem could not be mounted."
                );
            }
        } catch (\OMV\Exception $e) {
            throw $e;
        } catch (\Throwable $e) {
            throw new \OMV\Exception(
                "The array is active but its filesystem could not be mounted: %s",
                $e->getMessage()
            );
        }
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
        $output = [];
        $exitStatus = $this->runProcess(
            sprintf(
                "blkid -p -o value -s PTTYPE %s",
                escapeshellarg($path)
            ),
            $output,
            true
        );
        if ((0 === $exitStatus) && !empty(array_filter($output))) {
            return true;
        }
        $output = [];
        $exitStatus = $this->runProcess(
            sprintf(
                "blkid -p -o value -s TYPE %s",
                escapeshellarg($path)
            ),
            $output,
            true
        );
        if ((0 === $exitStatus) && !empty(array_filter($output))) {
            return true;
        }
        $output = [];
        $exitStatus = $this->runProcess(
            sprintf(
                "mdadm --examine %s",
                escapeshellarg($path)
            ),
            $output,
            true
        );
        if ((0 === $exitStatus) && !empty(array_filter($output))) {
            return true;
        }
        return false;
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
