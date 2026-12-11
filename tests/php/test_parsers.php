<?php
/**
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Small dependency-free parser tests for the MdRescue RPC service.
 * Run with: php tests/php/test_parsers.php
 */

namespace OMV\Rpc {
    abstract class ServiceAbstract
    {
        public function validateMethodContext($context, $required)
        {
        }
    }
}

namespace {
    if (!function_exists("is_block_device")) {
        function is_block_device($devicefile)
        {
            return true;
        }
    }
    if (!function_exists("binary_format")) {
        function binary_format($number)
        {
            return (string) $number;
        }
    }

    $stubDir = sys_get_temp_dir() . "/omv-md-rescue-php-stubs";
    @mkdir($stubDir . "/openmediavault", 0777, true);
    file_put_contents(
        $stubDir . "/openmediavault/functions.inc",
        "<?php\n"
    );
    set_include_path($stubDir . PATH_SEPARATOR . get_include_path());

    require_once __DIR__ .
        "/../../usr/share/openmediavault/engined/rpc/mdrescue.inc";

    function check($condition, $message)
    {
        if (!$condition) {
            fwrite(STDERR, "FAIL: " . $message . "\n");
            exit(1);
        }
    }

    $service = new \Engined\Rpc\OMVRpcServiceMdRescue();
    $reflection = new \ReflectionClass($service);
    $parseHeader = $reflection->getMethod("parseMdstatHeader");
    $parseHeader->setAccessible(true);
    $parseLine = $reflection->getMethod("parseMdstatLine");
    $parseLine->setAccessible(true);
    $normalize = $reflection->getMethod("normalizeState");
    $normalize->setAccessible(true);
    $buildTarget = $reflection->getMethod("buildTargetPartitionPath");
    $buildTarget->setAccessible(true);

    $active = $parseHeader->invoke(
        $service,
        "md0",
        "active raid1 sda1[0] sdb1[1]"
    );
    check($active["active"] === true, "active flag");
    check($active["level"] === "raid1", "raid level");
    check(count($active["members"]) === 2, "member count");
    check($active["members"][1]["devicefile"] === "/dev/sdb1", "member path");

    $lineArgs = [&$active, "      1046528 blocks super 1.2 [2/1] [U_]"];
    $parseLine->invokeArgs($service, $lineArgs);
    check($active["raid_devices"] === 2, "counts from continuation line");
    check($active["active_devices"] === 1, "active count");
    check($active["blocks"] === 1046528, "block count");

    $inactive = $parseHeader->invoke(
        $service,
        "md1",
        "inactive sdb1[1](S)"
    );
    check($inactive["inactive"] === true, "inactive flag");
    check($inactive["members"][0]["state"] === "spare", "spare state");

    $syncArgs = [
        &$active,
        "      [==>...] resync = 12.5% (123/456) finish=2.3min speed=1234K/sec"
    ];
    $parseLine->invokeArgs($service, $syncArgs);
    check($active["syncaction"] === "resync", "sync action");
    check(abs($active["syncprogress"] - 12.5) < 0.001, "sync progress");
    check($active["syncspeed"] === "1234K/sec", "sync speed");

    check($normalize->invoke($service, "clean, degraded") === "degraded", "degraded state");
    check($normalize->invoke($service, "clean, resyncing") === "recovering", "recovering state");
    check($normalize->invoke($service, "inactive") === "inactive", "inactive state");

    check(
        $buildTarget->invoke($service, "/dev/sda1", "/dev/sda", "/dev/sdb") ===
            "/dev/sdb1",
        "SATA partition clone path"
    );
    check(
        $buildTarget->invoke(
            $service,
            "/dev/nvme0n1p1",
            "/dev/nvme0n1",
            "/dev/nvme1n1"
        ) === "/dev/nvme1n1p1",
        "NVMe partition clone path"
    );

    echo "PHP parser checks passed.\n";
}
