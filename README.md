<p align="center">
  <a href="https://github.com/host4ideas/openmediavault-md-rescue">
    <img src="docs/banner.svg" alt="openmediavault-md-rescue - emergency assembly and reconnect recovery for OpenMediaVault Linux MD arrays" width="100%">
  </a>
</p>

<h1 align="center">openmediavault-md-rescue</h1>

<p align="center">
  <strong>When a disk is missing, the array should not take the NAS down with it.</strong><br>
  Read-only degraded assembly, metadata backups and reconnect recovery for
  OpenMediaVault Linux MD arrays.
</p>

<p align="center">
  <a href="https://www.openmediavault.org/"><img alt="OpenMediaVault 7.0+" src="https://img.shields.io/badge/OpenMediaVault-7.0%2B-0ea5e9?style=flat-square"></a>
  <a href="https://man7.org/linux/man-pages/man8/mdadm.8.html"><img alt="mdadm" src="https://img.shields.io/badge/mdadm-RAID%201%2F5%2F6%2F10-f97316?style=flat-square"></a>
  <a href="https://www.debian.org/"><img alt="Debian package" src="https://img.shields.io/badge/Debian-package-a81d33?style=flat-square&logo=debian&logoColor=white"></a>
  <a href="LICENSE"><img alt="GPL-3.0-only" src="https://img.shields.io/badge/License-GPL--3.0--only-22c55e?style=flat-square"></a>
  <a href="https://github.com/host4ideas/openmediavault-md-rescue/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/host4ideas/openmediavault-md-rescue?style=flat-square&color=f97316"></a>
  <a href="https://github.com/host4ideas/openmediavault-md-rescue/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/host4ideas/openmediavault-md-rescue/actions/workflows/ci.yml/badge.svg"></a>
  <a href="https://github.com/host4ideas/openmediavault-md-rescue/pulls"><img alt="PRs welcome" src="https://img.shields.io/badge/PRs-welcome-ec4899?style=flat-square"></a>
</p>

<p align="center">
  <a href="#the-problem">Problem</a> |
  <a href="#supported-layouts">Supported layouts</a> |
  <a href="#the-workbench-page">Workbench</a> |
  <a href="#how-it-works">How it works</a> |
  <a href="#install">Install</a> |
  <a href="#safety-model">Safety</a> |
  <a href="#troubleshooting">Troubleshooting</a>
</p>

---

> [!WARNING]
> These actions are designed to preserve the data on the array when used
> correctly, but they overwrite the selected replacement disk and can
> permanently change the array topology. A wrong disk selection, a stale
> member or a power loss during a rebuild can still cause data loss. Back up
> important data and verify the selected disks before proceeding.

> [!IMPORTANT]
> A degraded array is assembled **read-only** by default. It is not mounted
> read-write automatically. Use **Remount read-write** only after verifying the
> data. A degraded RAID 5/6/10 array can be made writable, but that is risky;
> reconnect the missing original member as soon as possible. If OMV
> auto-assembled a degraded array read-write before you opened this page, use
> **Remount read-only** before inspecting it.

> [!NOTE]
> This is a companion to the official `openmediavault-md` plugin. It does not
> replace the MD management UI and it does not change the array behind OMV's
> back without explicit confirmation. The recovery logic is unit-tested and
> statically validated, but controllers and firmware vary; test on non-critical
> hardware first and keep the recovery backup.

## The problem

A Linux MD array can be left **inactive** when one or more members are
disconnected, powered off before boot or not detected by udev. Linux then has
no `/dev/mdX` to mount, OMV reports the filesystem as **Missing**, and
SMB/NFS shares, containers and FileBrowser services lose their storage.

The official **Storage > Multiple Device** page can create, grow, remove and
recover arrays, but it does not provide a guarded emergency workflow for:

- starting an inactive RAID 1/5/6/10 array from the members that are present;
- mounting it read-only before allowing any writes;
- recording the original mdadm metadata and partition tables;
- restoring the original array after the missing disks are reconnected;
- wiping stale metadata from a replacement disk only after trying `--re-add`;
- converting a degraded two-disk Mirror to a single-disk array.

This plugin adds those emergency tools in a guarded Workbench workflow.

## Supported layouts

| Level | Missing members | Emergency behavior |
| :-- | :-- | :-- |
| RAID 1 / Mirror | 1 or more, at least 1 left | Assemble read-only, then optionally remount rw |
| RAID 5 | 1 | Assemble read-only degraded; do not write until checked |
| RAID 6 | 1 or 2 | Assemble read-only degraded; do not write until checked |
| RAID 10 | Layout-dependent, conservative | At most `copies - 1` missing; read-only first |
| RAID 0 | 1 or more | **Refused.** Every member is required; missing stripes cannot be reconstructed |
| Linear / container / multipath | Any | Not supported for emergency recovery |

A **complete RAID 0** (every member present) can still be assembled read-only
so its data can be copied or returned to service. A RAID 0 with a missing
member is never force-assembled by this plugin.

Automated member replacement (adding a new disk) is implemented for RAID 1.
For RAID 5/6/10, reconnect the original members first; use the official OMV MD
page for a replacement rebuild after the array has been verified read-only.

The boot-time assembly service remains deliberately limited to RAID 1. It
cannot safely prevent OMV's normal fstab mount from making a degraded RAID
5/6/10 array writable before you have inspected it.

## The fix

| Situation | Without this plugin | With this plugin |
| :-- | :-- | :-- |
| Inactive RAID 1/5/6/10 with enough members present | Manual `mdadm --assemble --force` | **Force assemble (read-only)** |
| Missing member prevents normal assembly | Manual and easy to mount rw by mistake | Read-only mount + explicit **Remount read-write** |
| Disks were reconnected but the array is still absent | Manual `mdadm --assemble --uuid` | **Reconnect / restore original array** |
| Degraded Mirror should become a single-disk array | Manual `--grow --raid-devices=1` | **Convert to single disk** |
| Reconnect a previously removed disk | Manual `wipefs` + `--zero-superblock` + `--add` | Guided `--re-add`, then wipe + add if needed |
| Replace a disk in a partitioned array | Manual `sgdisk` clone + add partition | Guided clone + add |
| Missing disk prevents boot every time | Manual initramfs/udev work | Optional RAID 1 boot-time assembly service |

## What is and is not destroyed

| Item | Effect |
| :-- | :-- |
| Data on the surviving array members | Not intentionally erased. Force-assemble, `--re-add`, `--add` and `--grow` operate on existing members and metadata; the plugin never creates or formats a new array. |
| Selected replacement disk or partition | `wipefs`, `mdadm --zero-superblock` and `sgdisk` overwrite its previous contents. Wiping is **off by default**; enable it only for a blank disk or after confirming the old contents are not needed. |
| RAID redundancy | Converting to a single disk preserves the surviving member's data but removes mirroring. The remaining disk becomes a single point of failure. |
| Degraded parity data | RAID 5/6 parity may be inconsistent while a member is missing. The array is mounted read-only until you explicitly make it writable. |
| `mdadm.conf` and initramfs | Rewritten after topology changes to keep boot consistent. A copy of the previous `mdadm.conf` is written to the recovery backup first. |
| File system | Not reformatted and not automatically checked. A stale or wrong member can still expose old data or prevent the file system from mounting; verify the array read-only first. |
| Recovery backups | Stored under `/var/lib/openmediavault-md-rescue/backups/` and kept until you remove them. |

"Preserves array data" means there is no intentional array-wide erase, not that
recovery is risk-free. A wrong disk selection, a stale member or a power loss
during a rebuild can still result in data loss.

## Features

| Feature | What it does |
| :-- | :-- |
| **Array overview** | Shows active, clean, degraded and inactive arrays, missing members, sync progress, mount state and read-only state. |
| **Analyze / dry run** | Prints the exact planned commands, safety findings and backup path without changing anything. |
| **Force assemble (read-only)** | Starts an inactive RAID 1/5/6/10 array from its present members, or a complete RAID 0, and mounts the filesystem read-only. |
| **Remount read-write** | Explicitly makes a read-only array writable after the user confirms the data is correct. |
| **Remount read-only** | Protects an already active array by switching its filesystem and MD device to read-only before inspection. |
| **Reconnect / restore** | Scans all attached disks for MD metadata and assembles the original array read-only, even when `/proc/mdstat` has no entry for it. |
| **Recovery backups** | Saves `mdadm.conf`, `fstab`, `/proc/mdstat`, `mdadm --detail`, `mdadm --examine` and partition tables before topology changes. |
| **Re-add first** | Tries `mdadm --re-add` before wiping a replacement disk. If re-add succeeds, nothing is wiped. |
| **Single-disk conversion** | Safely grows a degraded RAID 1 down to `--raid-devices=1` and rebuilds the initramfs. |
| **Recovery wizard** | Selects a target RAID 1 and a safe replacement disk/partition, then wipes, clones and adds it. |
| **Partition cloning** | Uses `sgdisk -R` and `sgdisk -G` when the array uses partitions instead of whole disks. |
| **Boot safety** | Optional `omv-md-rescue-assemble.service` runs before `local-fs-pre.target` and only assembles safe inactive RAID 1 arrays. |
| **Background tasks** | Long operations stream to the OMV task dialog instead of timing out the Web UI. |
| **Strict confirmations** | Actions that overwrite a replacement disk or change array topology require explicit confirmation. |

## The Workbench page

Open **Storage > Multiple Device (Rescue & Recovery)**.

The datatable auto-refreshes every 10 seconds and shows:

- **Device:** `/dev/md0`
- **Level:** RAID 1, RAID 5, RAID 6, RAID 10, ...
- **State:** active, clean, degraded, inactive, recovering
- **Active / Total:** e.g. `1 / 2`
- **Missing:** number of members not currently present
- **Members:** e.g. `/dev/sda1 (active sync)`, `missing (removed)`
- **Sync / Rebuild:** progress and speed
- **Mounted:** filesystem visibility
- **Read-only:** whether the mounted filesystem is read-only

Toolbar actions:

1. **Analyze / dry run** - shows what the selected action would do without changing anything.
2. **Force assemble (read-only)** - enabled for inactive arrays with enough members. RAID 0 is only enabled when every member is present.
3. **Remount read-write** - enabled for a mounted read-only array after you verify the data.
4. **Remount read-only** - protects an active array before inspecting a degraded state.
5. **Convert to single disk** - enabled only for an active degraded 2-disk RAID 1 with one member and no running sync.
6. **Recover / replace disk** - opens the guided RAID 1 member-recovery wizard.
7. **Reconnect / restore original array** - scans disks for MD metadata and restores a disconnected original array read-only.
8. **Update mdadm.conf & initramfs** - refreshes boot metadata at any time.
9. **Settings** - enables the optional RAID 1 boot-time service.

The recovery wizard asks for:

- **Target RAID array** - filtered to RAID 1 arrays that can accept a member.
- **Replacement disk or partition** - filtered to unmounted, non-swap, non-MD devices.
- **Wipe old superblock and partition table** - default **off**.
- **Clone partition table from healthy member** - default off; required when the
  healthy member is a partition and a whole disk is selected.

A **Dry run** button in the wizard runs the same analysis without touching the
candidate disk.

## How it works

```mermaid
flowchart TD
    A[Open Rescue & Recovery] --> B{Array state}
    B -->|inactive| C[Analyze / dry run]
    C --> D[Force assemble read-only]
    D --> E[Mount read-only]
    E --> F{Data correct?}
    F -->|yes| G[Remount read-write]
    F -->|no| H[Reconnect original disks]
    B -->|degraded RAID 1| I{What do you want?}
    I -->|keep mirror| J[Recover / replace disk]
    I -->|run on one disk| K[Convert to single disk]
    J --> L[Backup metadata]
    L --> M[Try --re-add first]
    M -->|failed| N[Wipe / clone / add]
    M -->|succeeded| O[Rebuild]
    B -->|disconnected| P[Reconnect / restore]
    P --> Q[Scan disks for MD metadata]
    Q --> R[Assemble original array read-only]
    H --> P
```

- RPC work runs through `OMV\Rpc\ServiceAbstract::execBgProc()` and streams
  output to the OMV task dialog.
- All external commands are built with `escapeshellarg()` and executed through
  `OMV\System\Process` (synchronous helpers) or the OMV background executor.
- `mdadm.conf` is synchronized by a small helper that preserves the OMV header,
  `HOMEHOST`, `MAILADDR` / `MAILFROM` and `PROGRAM` directives.
- Force-assembled arrays use `mdadm --readonly` and are mounted with `ro`.
- **Remount read-write** runs `mdadm --readwrite` before remounting the
  filesystem, so the block device and the filesystem are both writable.
- **Remount read-only** remounts the filesystem first and then switches the MD
  device to read-only, so an already active degraded array can be protected
  without stopping it.
- The reconnect scan reads `mdadm --examine` metadata from all attached block
  devices, groups it by array UUID and only assembles the selected original
  array. It never wipes or recreates an array.
- Reconnect restore does not rebuild missing members. It starts the original
  array read-only; use the official OMV MD page to add or rebuild a replacement
  after verifying the data.
- The boot service is deliberately limited to RAID 1 and refuses arrays with
  more than one missing member.

## Safety model

The plugin refuses to proceed when:

- a degraded RAID 0 would need force-assembly;
- the RAID level is unsupported for read-only recovery;
- there are not enough members for the selected level;
- the array size cannot be determined from the metadata;
- the reconnect scan finds duplicate member slots, which means a stale disk is still attached;
- the array is inactive when a conversion or member add is requested;
- a sync/rebuild is already running;
- the selected disk or any of its partitions is mounted;
- the selected disk is used as swap;
- the selected disk is a member of any MD array;
- the selected disk is a partition of the healthy member's disk;
- the replacement is too small;
- the array uses partitions and partition cloning is disabled;
- partition cloning is requested without wiping;
- the candidate disk contains filesystem or partition-table signatures while
  wiping is disabled;
- the candidate contains MD metadata for a different array while wiping is
  disabled.

The RPC methods re-run these checks inside the background task before any
target-changing command, not just when the UI is rendered.

## Recovery backups

Before force-assembling, converting, adding a member or restoring an array,
the plugin creates:

```text
/var/lib/openmediavault-md-rescue/backups/<timestamp>-<random>/
```

It contains:

- `mdadm.conf`
- `fstab`
- `mdstat.txt`
- `mdadm-detail.txt`
- `mdadm-scan.txt`
- `mdadm-examine-<device>.txt` for every member
- `partition-table-<disk>.sgdisk` or `.sfdisk`
- `README.txt`

The backups are not restored automatically. They are there so you can inspect
the original metadata or restore a partition table manually if a recovery step
goes wrong.

## Install

### 1. Download the release

On the OMV host:

```sh
VERSION=1.1.0
cd /tmp

curl -fLO "https://github.com/host4ideas/openmediavault-md-rescue/releases/download/v${VERSION}/openmediavault-md-rescue_${VERSION}_all.deb"
curl -fLO "https://github.com/host4ideas/openmediavault-md-rescue/releases/download/v${VERSION}/openmediavault-md-rescue_${VERSION}_all.deb.sha256"

sha256sum -c "openmediavault-md-rescue_${VERSION}_all.deb.sha256"
```

The latest release is at
<https://github.com/host4ideas/openmediavault-md-rescue/releases/latest>.

### 2. Install the package

```sh
sudo dpkg -i "/tmp/openmediavault-md-rescue_1.1.0_all.deb"
sudo apt-get -f install
```

The package triggers `restart-engined` and `update-workbench`. To force a
refresh:

```sh
sudo omv-mkworkbench all
sudo systemctl restart openmediavault-engined
```

### 3. Open the plugin

1. Open **Storage > Multiple Device (Rescue & Recovery)**.
2. Select the array row.
3. Use **Analyze / dry run** first.
4. For an inactive array, use **Force assemble (read-only)**.
5. Verify the data. Use **Remount read-write** only if you are sure.
6. If the array is missing from `/proc/mdstat`, open
   **Reconnect / restore original array** and scan for the original metadata.
7. For a degraded RAID 1, use **Recover / replace disk** to rebuild the mirror,
   or **Convert to single disk** to run permanently on one member.

## Build from source

Only needed if you want to modify the plugin:

```sh
git clone https://github.com/host4ideas/openmediavault-md-rescue.git
cd openmediavault-md-rescue

sudo apt-get update
sudo apt-get install -y build-essential debhelper devscripts

sh ./build.sh
sudo dpkg -i ../openmediavault-md-rescue_1.1.0_all.deb
sudo apt-get -f install
```

`build.sh` fixes executable bits and runs `dpkg-buildpackage -us -uc`.

## Configuration

The settings page has one option:

| Setting | Default | Description |
| :-- | :-- | :-- |
| `enable_auto_degraded_boot` | `false` | Deploy `omv-md-rescue-assemble.service` before `local-fs-pre.target`. |

When enabled, the service runs the boot helper on every boot. It only touches
inactive RAID 1 arrays with enough members to be recoverable. It never mounts
filesystems and never assembles RAID 0/5/6/10. Multi-level recovery is done
manually from the Workbench page so the array can be mounted read-only first.

## RPC API

All methods require the `OMV_ROLE_ADMINISTRATOR` context.

| Method | Purpose |
| :-- | :-- |
| `getArrays` | Enumerates active and inactive arrays plus sync, missing and mount state. |
| `getCandidateDisks` | Lists unmounted, non-swap, non-MD disks and partitions. |
| `getRecoverableArrays` | Scans attached disks for MD metadata and groups it by array UUID. |
| `forceAssemble` | Background task: assemble an inactive array read-only and mount it. |
| `remountReadWrite` | Background task: make a read-only array writable. |
| `remountReadOnly` | Background task: make an active array read-only. |
| `convertSingleDisk` | Background task: convert a degraded RAID 1 to one device. |
| `addMember` | Background task: try `--re-add`, then wipe/clone/add a RAID 1 member. |
| `analyze` | Background task: dry-run analysis for an array or a member-recovery candidate. |
| `restoreArray` | Background task: assemble a detected original array read-only. |
| `updateInitramfs` | Background task: synchronize mdadm.conf and rebuild initramfs. |
| `getSettings` / `setSettings` | Read and write the boot-service setting. |

## Boot-time service

The optional unit is installed at:

```text
/etc/systemd/system/omv-md-rescue-assemble.service
```

It runs:

```text
/usr/lib/openmediavault-md-rescue/omv-md-rescue-boot.py
```

and is ordered:

```ini
DefaultDependencies=no
After=systemd-udev-settle.service
Before=local-fs-pre.target shutdown.target
```

Only inactive arrays whose metadata says **RAID 1** are considered. A two-disk
mirror needs one available member; larger mirrors need all but one member.

## Troubleshooting

<details>
<summary><strong>The page is missing after installation</strong></summary>

```sh
sudo omv-mkworkbench all
sudo systemctl restart openmediavault-engined
journalctl -u openmediavault-engined -n 100 --no-pager
```

</details>

<details>
<summary><strong>No arrays are listed</strong></summary>

The main page reads `/proc/mdstat` and `mdadm` directly. Check the CLI:

```sh
cat /proc/mdstat
sudo mdadm --detail --scan
```

If a disconnected array is missing entirely, open
**Reconnect / restore original array**. That page scans the attached disks for
MD metadata even when `/proc/mdstat` has no entry.

</details>

<details>
<summary><strong>The array is assembled but the filesystem is read-only</strong></summary>

This is intentional. Verify the data, then press **Remount read-write**.

From the CLI, the equivalent is:

```sh
sudo mdadm --readwrite /dev/md0
sudo mount -o remount,rw /srv/<mountpoint>
```

Do not do this for a degraded RAID 5/6 unless you understand the risk.

</details>

<details>
<summary><strong>The filesystem did not mount</strong></summary>

The array is still assembled. Check:

```sh
lsblk -f /dev/md0
findmnt
journalctl -k | tail -100
```

The task output contains the exact mount error. Mount it manually read-only:

```sh
sudo mkdir -p /mnt/rescue
sudo mount -o ro /dev/md0 /mnt/rescue
```

</details>

<details>
<summary><strong>The replacement disk is not offered by the wizard</strong></summary>

The wizard hides disks that are mounted, used as swap, or members of any MD
array. Check:

```sh
findmnt
swapon --show
lsblk -o NAME,PATH,TYPE,MOUNTPOINT,FSTYPE,SIZE
sudo mdadm --detail --scan
```

A disk with old metadata but no active array membership should still appear.
Leave wiping disabled only if the disk is empty or the plugin can re-add its
matching metadata. Otherwise enable **Wipe old superblock and partition table**.

</details>

<details>
<summary><strong>Re-add did not work</strong></summary>

The plugin first tries:

```sh
sudo mdadm --manage /dev/md0 --re-add /dev/sdb1
```

If that fails, the old metadata cannot be reused. Enable wiping to overwrite
the candidate, or choose a blank disk. The task output shows the exact reason.

</details>

<details>
<summary><strong>RAID 0 is not offered after a disk failure</strong></summary>

This is intentional. RAID 0 has no redundancy, so a missing member means
missing stripes. Reconnect every original disk before attempting an assembly.
A complete RAID 0 can be assembled read-only; a degraded RAID 0 is refused.

</details>

<details>
<summary><strong>Where are the backups?</strong></summary>

```sh
sudo ls -lah /var/lib/openmediavault-md-rescue/backups/
```

Each backup directory contains `mdadm.conf`, `fstab`, `mdstat.txt`,
`mdadm-detail.txt`, `mdadm-scan.txt`, member `mdadm --examine` output and
partition-table backups.

</details>

<details>
<summary><strong>The task dialog stays open or reports a failure</strong></summary>

The dialog shows the exact command failure. Common causes are a disk that
became busy, a smaller replacement, or a missing `sgdisk` package. Verify:

```sh
sudo apt-get install -y mdadm gdisk parted fdisk util-linux
sudo omv-salt deploy run mdrescue
```

</details>

<details>
<summary><strong>Boot service did not assemble the array</strong></summary>

Check the journal:

```sh
journalctl -b -u omv-md-rescue-assemble.service
```

The helper intentionally skips non-RAID 1 arrays and arrays with more than one
missing member. Assemble RAID 5/6/10 manually from the Workbench page so the
filesystem can be mounted read-only first.

</details>

## Uninstall

```sh
sudo dpkg -r openmediavault-md-rescue
```

The postrm script disables and removes the boot service. It does not modify
`/etc/mdadm/mdadm.conf`, the arrays or the recovery backups.

To remove the configuration object too:

```sh
sudo dpkg -P openmediavault-md-rescue
```

## Development

```text
.
├── .github/workflows/ci.yml
├── debian/                              # Debian packaging
├── docs/banner.svg                      # README banner
├── srv/salt/omv/deploy/mdrescue/        # Salt state and helpers
├── tests/                               # boot parser tests and asset validation
└── usr/share/openmediavault/            # Workbench, RPC, datamodels and confdb
```

Run the checks locally:

```sh
python3 -m unittest discover -s tests -v
python3 tests/validate_assets.py
php -l usr/share/openmediavault/engined/module/mdrescue.inc
php -l usr/share/openmediavault/engined/rpc/mdrescue.inc
php tests/php/test_parsers.php
```

CI runs the tests, validates the assets, lints the PHP, checks shell syntax and
builds the Debian package.

## License

[GPL-3.0-only](LICENSE).

This project is not affiliated with OpenMediaVault or the mdadm project.
OpenMediaVault, mdadm, systemd and the Linux kernel MD subsystem are
acknowledged with gratitude.
