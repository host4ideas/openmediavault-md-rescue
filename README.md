<p align="center">
  <a href="https://github.com/host4ideas/openmediavault-md-rescue">
    <img src="docs/banner.svg" alt="openmediavault-md-rescue — emergency assembly and member recovery for OpenMediaVault RAID 1 arrays" width="100%">
  </a>
</p>

<h1 align="center">openmediavault-md-rescue</h1>

<p align="center">
  <strong>When one mirror disk is missing, the array should not take the NAS down with it.</strong><br>
  Emergency assembly, single-disk conversion and guided member recovery for
  OpenMediaVault Linux MD RAID 1 arrays.
</p>

<p align="center">
  <a href="https://www.openmediavault.org/"><img alt="OpenMediaVault 7.0+" src="https://img.shields.io/badge/OpenMediaVault-7.0%2B-0ea5e9?style=flat-square"></a>
  <a href="https://man7.org/linux/man-pages/man8/mdadm.8.html"><img alt="mdadm" src="https://img.shields.io/badge/mdadm-RAID%201-f97316?style=flat-square"></a>
  <a href="https://www.debian.org/"><img alt="Debian package" src="https://img.shields.io/badge/Debian-package-a81d33?style=flat-square&logo=debian&logoColor=white"></a>
  <a href="LICENSE"><img alt="GPL-3.0-only" src="https://img.shields.io/badge/License-GPL--3.0--only-22c55e?style=flat-square"></a>
  <a href="https://github.com/host4ideas/openmediavault-md-rescue/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/host4ideas/openmediavault-md-rescue?style=flat-square&color=f97316"></a>
  <a href="https://github.com/host4ideas/openmediavault-md-rescue/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/host4ideas/openmediavault-md-rescue/actions/workflows/ci.yml/badge.svg"></a>
  <a href="https://github.com/host4ideas/openmediavault-md-rescue/pulls"><img alt="PRs welcome" src="https://img.shields.io/badge/PRs-welcome-ec4899?style=flat-square"></a>
</p>

<p align="center">
  <a href="#the-problem">Problem</a> ·
  <a href="#the-workbench-page">Workbench</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#quick-start">Quick start</a> ·
  <a href="#safety-model">Safety</a> ·
  <a href="#troubleshooting">Troubleshooting</a>
</p>

---

> [!WARNING]
> These actions are designed to preserve the data on the array when used
> correctly, but they overwrite the selected replacement disk and can
> permanently change the array topology. A wrong disk selection, a stale
> member or a power loss during a rebuild can still cause data loss. Back up
> important data and verify the selected disks before proceeding.

> [!NOTE]
> This is a companion to the official `openmediavault-md` plugin. It does not
> replace the MD management UI and it does not change the array behind OMV's
> back without explicit confirmation.

## The problem

A two-disk RAID 1 array can be left **inactive** by `mdadm` when one member is
disconnected or powered off before boot. Linux then has no `/dev/md0` to mount,
OMV reports the filesystem as **Missing**, and SMB/NFS shares, containers and
FileBrowser services lose their storage.

The official **Storage > Multiple Device** page can create, grow, remove and
recover arrays, but it does not provide a one-click workflow for:

- force-assembling an inactive degraded mirror;
- permanently converting a degraded two-disk mirror to a one-disk array;
- wiping stale metadata from a reconnected disk before adding it back;
- cloning the healthy disk's partition table onto a replacement disk.

This plugin adds those emergency tools in a guarded Workbench workflow.

## The fix

| Situation | Without this plugin | With this plugin |
| :-- | :-- | :-- |
| Inactive two-disk RAID 1 with one member present | Manual `mdadm` and `mount -a` | **Force assemble** + mount |
| Degraded mirror should become a single-disk array | Manual `--grow --raid-devices=1` | **Convert to single disk** |
| Reconnect a previously removed disk | Manual `wipefs` + `--zero-superblock` + `--add` | Guided wipe + add |
| Replace a disk in a partitioned array | Manual `sgdisk` clone + add partition | Guided clone + add |
| Missing disk prevents boot every time | Manual initramfs/udev work | Optional boot-time assembly service |

## What is and is not destroyed

| Item | Effect |
| :-- | :-- |
| Data on the healthy array member | Not intentionally erased. Force-assemble, `--add` and `--grow` operate on existing members and metadata; the plugin never creates or formats a new array. |
| Selected replacement disk or partition | `wipefs`, `mdadm --zero-superblock` and `sgdisk` overwrite its previous contents. Use a blank disk, or verify and back it up first. |
| RAID redundancy | Converting to a single disk preserves the surviving member's data but removes mirroring. The remaining disk becomes a single point of failure. |
| `mdadm.conf` and initramfs | Rewritten after topology changes to keep boot consistent. Back them up before changing the array. |
| File system | Not reformatted. A stale or wrong member can still expose old data or prevent the file system from mounting; verify the array read-only before making it writable. |

"Preserves array data" means there is no intentional array-wide erase, not that
recovery is risk-free. A wrong disk selection, a stale member or a power loss
during a rebuild can still result in data loss.

## Features

| Feature | What it does |
| :-- | :-- |
| **Array overview** | Shows active, clean, degraded and inactive arrays, members, sync progress and mount state. |
| **Force assemble** | Stops an inactive node, runs `mdadm --assemble --force --run`, updates `mdadm.conf` and mounts the filesystem. |
| **Single-disk conversion** | Safely grows a degraded RAID 1 down to `--raid-devices=1` and rebuilds the initramfs. |
| **Recovery wizard** | Selects a target array and a safe replacement disk/partition, then wipes, clones and adds it. |
| **Partition cloning** | Uses `sgdisk -R` and `sgdisk -G` when the array uses partitions instead of whole disks. |
| **Boot safety** | Optional `omv-md-rescue-assemble.service` runs before `local-fs-pre.target` and only assembles safe inactive RAID 1 arrays. |
| **Background tasks** | Long operations stream to the OMV task dialog instead of timing out the Web UI. |
| **Strict confirmations** | Actions that overwrite a replacement disk or change array topology require explicit confirmation; the recovery wizard warns before wiping the target. |

## The Workbench page

Open **Storage > Multiple Device (Rescue & Recovery)**.

The datatable auto-refreshes every 10 seconds and shows:

- **Device:** `/dev/md0`
- **Level:** RAID 1, RAID 5, ...
- **State:** active, clean, degraded, inactive, recovering
- **Active / Total:** e.g. `1 / 2`
- **Members:** e.g. `/dev/sda1 (active sync)`, `missing (removed)`
- **Sync / Rebuild:** progress and speed
- **Mounted:** filesystem visibility

Toolbar actions:

1. **Force assemble** — enabled only for inactive arrays with detected members.
2. **Convert to single disk** — enabled only for an active degraded 2-disk RAID 1 with one member and no running sync.
3. **Recover / replace disk** — opens the guided wizard for a recoverable array.
4. **Update mdadm.conf & initramfs** — refreshes boot metadata at any time.
5. **Settings** — enables the optional boot-time service.

The recovery wizard asks for:

- **Target RAID array** — filtered to arrays that can accept a member.
- **Replacement disk or partition** — filtered to unmounted, non-swap, non-MD devices.
- **Wipe old superblock and partition table** — default on.
- **Clone partition table from healthy member** — default off; required when the
  healthy member is a partition and a whole disk is selected.

## How it works

```mermaid
flowchart TD
    A[Open Rescue & Recovery] --> B{Array state}
    B -->|inactive| C[Force assemble]
    B -->|degraded RAID 1| D{What do you want?}
    D -->|keep mirror| E[Recover / replace disk]
    D -->|run on one disk| F[Convert to single disk]
    C --> G[Assemble + mount + update mdadm.conf]
    E --> H[Validate disk safety]
    H --> I[Wipe / clone / add]
    I --> J[Update mdadm.conf + initramfs]
    F --> J
    G --> K[Filesystem online]
    J --> L[Rebuild or clean single-disk array]
```

- RPC work runs through `OMV\Rpc\ServiceAbstract::execBgProc()` and streams
  output to the OMV task dialog.
- All external commands are built with `escapeshellarg()` and executed through
  `OMV\System\Process` (synchronous helpers) or the OMV background executor.
- `mdadm.conf` is synchronized by a small helper that preserves the OMV header,
  `HOMEHOST`, `MAILADDR` / `MAILFROM` and `PROGRAM` directives.
- The boot service is deliberately limited to RAID 1 and refuses arrays with
  more than one missing member.

## Safety model

The plugin refuses to proceed when:

- the array is not RAID 1 for single-disk conversion or member recovery;
- the array is inactive when a conversion or `--add` is requested;
- a sync/rebuild is already running;
- the selected disk or any of its partitions is mounted;
- the selected disk is used as swap;
- the selected disk is a member of any MD array;
- the selected disk is a partition of the healthy member's disk;
- the replacement is too small;
- the array uses partitions and partition cloning is disabled;
- partition cloning is requested without wiping;
- the candidate disk still has filesystem, partition-table or MD signatures
  while wiping is disabled.

The RPC methods re-run these checks inside the background task before any
target-changing command, not just when the UI is rendered.

## Quick start

### 1. Build

On the OMV host:

```sh
git clone https://github.com/host4ideas/openmediavault-md-rescue.git
cd openmediavault-md-rescue

sudo apt-get update
sudo apt-get install -y build-essential debhelper devscripts

sh ./build.sh
```

The package is written to:

```text
../openmediavault-md-rescue_1.0.0_all.deb
```

`build.sh` fixes executable bits and runs `dpkg-buildpackage -us -uc`.

### 2. Install

```sh
sudo dpkg -i ../openmediavault-md-rescue_1.0.0_all.deb
sudo apt-get -f install
```

The package triggers `restart-engined` and `update-workbench`. To force a
refresh:

```sh
sudo omv-mkworkbench all
sudo systemctl restart openmediavault-engined
```

### 3. Recover

1. Open **Storage > Multiple Device (Rescue & Recovery)**.
2. Select the array row.
3. Use **Force assemble** first if the state is **inactive**.
4. Use **Recover / replace disk** to rebuild the mirror, or
   **Convert to single disk** to permanently run on one member.
5. Watch the task dialog and the datatable progress column.

## Configuration

The settings page has one option:

| Setting | Default | Description |
| :-- | :-- | :-- |
| `enable_auto_degraded_boot` | `false` | Deploy `omv-md-rescue-assemble.service` before `local-fs-pre.target`. |

When enabled, the service runs the boot helper on every boot. It only touches
inactive RAID 1 arrays with enough members to be recoverable. It never mounts
filesystems and never assembles RAID 0/5/6.

## RPC API

All methods require the `OMV_ROLE_ADMINISTRATOR` context.

| Method | Purpose |
| :-- | :-- |
| `getArrays` | Enumerates active and inactive arrays plus sync state. |
| `getCandidateDisks` | Lists unmounted, non-swap, non-MD disks and partitions. |
| `forceAssemble` | Background task: assemble an inactive array and mount it. |
| `convertSingleDisk` | Background task: convert a degraded RAID 1 to one device. |
| `addMember` | Background task: wipe/clone/add a replacement member. |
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

The page reads `/proc/mdstat` and `mdadm` directly. Check the CLI:

```sh
cat /proc/mdstat
sudo mdadm --detail --scan
```

Inactive arrays without any connected member cannot be force-assembled.

</details>

<details>
<summary><strong>Force assemble succeeded but the filesystem is still missing</strong></summary>

The array was assembled but the filesystem could not be mounted. Check:

```sh
lsblk -f /dev/md0
sudo mount -a
journalctl -k | tail -100
```

The task output contains the exact mount error.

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

A disk with old metadata but no active array membership should still appear;
enable **Wipe old superblock and partition table** before adding it.

</details>

<details>
<summary><strong>The task dialog stays open or reports a failure</strong></summary>

The dialog shows the exact command failure. Common causes are a disk that
became busy, a smaller replacement, or a missing `sgdisk` package. Verify:

```sh
sudo apt-get install -y mdadm gdisk util-linux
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
missing member. Assemble those manually, then use the recovery tools.

</details>

## Uninstall

```sh
sudo dpkg -r openmediavault-md-rescue
```

The postrm script disables and removes the boot service. It does not modify
`/etc/mdadm/mdadm.conf` or the arrays.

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
