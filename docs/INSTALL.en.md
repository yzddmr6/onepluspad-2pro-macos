<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Installation, upgrades and recovery

[中文](INSTALL.md)

This page goes in order: preparation, getting the source, building the bundle, installing, after installation, upgrades, multi-boot and recovery, followed by the messages the tools print and what to do about each. If an AI assistant does the work for you, have it read the [AI assistant install procedure](AGENT-INSTALL.en.md).

> [!CAUTION]
> A fresh installation erases all user data of Android, Linux and macOS on the tablet. The installer backs up only the partition table and the boot partitions, not your files. Back them up yourself first.

## Preparation

### Tablet

| Item | Requirement |
| --- | --- |
| Model | OnePlus Pad 2 Pro, model OPD2413. The same tablet flashed with the global OxygenOS, whose project ID becomes 24976, also works |
| Memory and storage | 12 GB or 16 GB of RAM, 256 GB or 512 GB of storage. The 8 GB RAM version is not supported |
| Bootloader | Unlocked |
| Active slot | A: `fastboot getvar current-slot` shows `a` |
| Stock system | Development and testing use ColorOS 16 `OPD2413_11.C.34_1340_202607031844`, the update package the bundled stock firmware comes from; installation on ColorOS 15 (`A.25`) has also worked. Do not move to ColorOS 17, for the reason in [Do not take Android system updates](#do-not-take-android-system-updates) |

Ubuntu does not need to be installed first. Unlocking the bootloader itself erases the tablet, so back up before unlocking; this project does not describe how to unlock. On a tablet already updated to ColorOS 17, first make sure it can still enter bootloader fastboot (see [Entering fastboot](#entering-fastboot)). Charge the tablet fully before you start.

If slot B is active (common on a tablet that has taken a system update), do not switch with `fastboot --set-active=a`: it does not swap the vbmeta partitions' types, so the installer refuses, and slot A still holds the older Android. Instead, in the stock system on slot B, install the full package of the same version from Settings → Software update → Local install; the system writes it to slot A and restarts from slot A. Start once `current-slot` reads `a`.

### Build computer

The bundle has to be built locally; see [why](FAQ.en.md#why-do-i-have-to-build-it-myself-instead-of-downloading-it). The requirements below are for the recommended prebuilt mode (`--prebuilt auto`). A full source build also needs Docker, the Xcode SDKs and the KDK; see the [build guide](BUILD.en.md).

| Item | Requirement |
| --- | --- |
| System | x86_64 Linux (including Windows WSL2 with KVM enabled). `/dev/kvm` exists and the current user can read and write it (is in the `kvm` group) |
| Python | 3.12 or newer |
| Programs | On Ubuntu 24.04: `sudo apt install git tar cpio dpkg zstd file busybox-static qemu-system-x86 mtools python3-cryptography liblzfse1`. The check at the start of the build lists everything that is missing |
| Space | 35 GiB free on the file system of `--output`, which must support sparse files (ext4, XFS and Btrfs do). Building again in the same output directory needs about 25 GiB |
| Network | The first build downloads about 13 GiB of system files from Apple's servers and the prebuilt archives from this repository's GitHub Release |

Prebuilt mode needs no Docker, no Xcode, no KDK and no Apple account.

### Install computer

| Item | Requirement |
| --- | --- |
| System | Linux, macOS or Windows. It can be the build computer |
| Python | 3.11 or newer |
| Programs | `fastboot` (Android platform-tools; on Ubuntu, `sudo apt install fastboot adb`; on Windows, `fastboot.exe` from Google Platform Tools) |
| Files | The source of the same version used for the build, and the bundle directory the build produced |
| Connection | A USB-C data cable |

On Linux, install the udev rule once (run in the source directory). It lets the current user open the USB serial port of the installer environment and keeps ModemManager away from that port. Without it, or with an older copy, the installer stops before booting the tablet and prints these two commands. macOS and Windows computers do not need this step.

```sh
sudo install -m 644 tools/installer/70-onepluspad-2pro-macos-installer.rules /etc/udev/rules.d/
sudo udevadm control --reload
```

On Windows, run `python tools\install` directly; no `usbipd` USB forwarding is needed. When the tablet is in bootloader fastboot, if Device Manager shows an unbound `Android` device (`VID_18D1&PID_D00D`), install the official Google USB Driver once and assign `Android Bootloader Interface` to it. The RAM installer's USB serial port uses Windows' built-in `usbser.sys` without extra drivers; if the tablet was previously bound with `usbipd`, release it first from an elevated shell with `usbipd unbind --all`. When building in WSL2, run `tools/build` inside WSL2 as in [Building the bundle](#building-the-bundle), then run `python tools\install` natively on Windows with `--bundle` pointing to `\\wsl.localhost\<distro>\...` and `--work` on a local Windows drive.

### Entering fastboot

Installation, upgrades and recovery all start from bootloader fastboot; fastbootd does not work. To get there:

- from Android: enable USB debugging and run `adb reboot bootloader` on the computer, or use the method you used to enter fastboot when unlocking the bootloader;
- from Ubuntu: run `sudo reboot bootloader`;
- with this project's macOS installed: hold a volume key while powering on to open the boot menu, then choose `Fastboot`;
- from any state, including a boot loop or no response: hold the power key and volume down together for about 10 seconds and release them when the fastboot screen appears.

Once it is connected, check it (`fastboot getvar` prints its result on standard error):

```sh
fastboot devices
fastboot -s SERIAL getvar is-userspace 2>&1
fastboot -s SERIAL getvar current-slot 2>&1
fastboot -s SERIAL getvar unlocked 2>&1
```

`SERIAL` is the serial number in the first column of `fastboot devices`; replace it with yours in every command below. The three values must be `is-userspace: no` (bootloader fastboot), `current-slot: a` and `unlocked: yes`. If it shows `is-userspace: yes`, the tablet is in fastbootd: run `fastboot -s SERIAL reboot bootloader`.

## Getting the source

```sh
mkdir -p ~/erhai-macos
cd ~/erhai-macos
git clone --branch main https://github.com/yzddmr6/onepluspad-2pro-macos.git
cd onepluspad-2pro-macos
cat VERSION
```

The `main` branch changes only at a release and holds the latest [Release](https://github.com/yzddmr6/onepluspad-2pro-macos/releases); `cat VERSION` must print the version at the top of the Releases page. `dev` is work in progress: it does not match the Release's prebuilt archives and cannot be used to install. The source archive attached to a Release works as well.

Run every command below in the source directory. The examples on this page keep the download cache, the build output and the installation backups under `~/erhai-macos`, outside the source directory:

| Directory | Purpose |
| --- | --- |
| `~/erhai-macos/onepluspad-2pro-macos` | Source |
| `~/erhai-macos/inputs` | `--inputs`: download and product caches, reused by later builds |
| `~/erhai-macos/build` | `--output`: build output; the bundle is its `bundle-<layout>` |
| `~/erhai-macos/install-1` | `--work`: backups of the first installation, kept for good; every later installation uses a new directory |

## Building the bundle

Choose a layout (`--layout`) first. The installer shrinks Android's `userdata` to 16 GiB by default; layouts with Linux split the remaining space evenly between Linux and macOS.

| `--layout` | Systems | 512 GB model | 256 GB model |
| --- | --- | --- | --- |
| `macos` | macOS only (`userdata` keeps a 16 GiB placeholder) | macOS about 443 GiB | macOS about 201 GiB |
| `android-macos` | Stock Android and macOS | Android 16 GiB, macOS about 443 GiB | Android 16 GiB, macOS about 201 GiB |
| `linux-macos` | Ubuntu and macOS | Linux system 60 GiB and data about 162 GiB, macOS about 221 GiB | Linux system 60 GiB and data about 41 GiB, macOS about 100 GiB |
| `android-linux-macos` | Stock Android, Ubuntu and macOS | Android 16 GiB, Linux as in the row above, macOS about 221 GiB | Android 16 GiB, Linux as in the row above, macOS about 100 GiB |

The macOS figure is the size of the system disk; a 1 GiB `macos_esp` and an 8 MiB `macos_nvram` come in addition. Layouts with Linux only create empty Linux partitions; Ubuntu has to be prepared separately, see [Adding Ubuntu](#layouts-with-linux-adding-ubuntu).

**Language and region**: the installed system defaults to Simplified Chinese and China's time zone, and Wi‑Fi follows China's (CN) rules; all of this is decided at build time. To use the tablet in another country, or to replace the default account, write a recipe before building and pass it with `--recipe`; the format is in the [build guide](BUILD.en.md#custom-account-and-files).

Run with `--dry-run` first: it only checks and lists the steps it would run.

```sh
tools/build bundle --prebuilt auto --layout macos \
  --inputs ~/erhai-macos/inputs --output ~/erhai-macos/build --dry-run
```

When the check passes, build without `--dry-run`:

```sh
tools/build bundle --prebuilt auto --layout macos \
  --inputs ~/erhai-macos/inputs --output ~/erhai-macos/build
```

| Option | Meaning |
| --- | --- |
| `--prebuilt auto` | Downloads the prebuilt archives from the Release whose number is in `VERSION`. Without this option the build is a full source build, and the check reports missing SDKs, KDK and Docker |
| `--layout` | One of the four above. The installation must use the same layout |
| `--disk-gib 256` | **Required on the 256 GB model.** Without it the bundle is built for 512 GB, and the installer refuses it |
| `--android-gib N`, `--linux-gib N` | Optional sizes in GiB for Android's `userdata` (at least 16) and for Linux in total (at least 68, of which the system takes a fixed 60). If you use them, pass the same values to the installer |
| `--inputs` | May be a new, empty directory. Downloaded prebuilt archives go to its `prebuilt/v<version>/`, cached build products to `products/` |
| `--output` | Must be outside the source directory. Keep it on the same file system as `--inputs`; otherwise the cache keeps a second copy of the system disk in `--inputs` |
| `--recipe` | Optional; sets the account, language and region (the region sets the Wi‑Fi country); see “Language and region” above |

The first step checks host programs, KVM, disk space and inputs, lists every problem at once and builds nothing:

```text
Preflight found 2 problem(s); nothing was built:
  - host: liblzfse not found (... Debian/Ubuntu package liblzfse1)
  - disk: /home has 20 GiB free; this build needs about 35 GiB
```

Fix them as described under [messages](#while-building) and run again. Each later step prints a `==>` line; a successful build ends with:

```text
==> Preflight: host tools, KVM, disk space and inputs are in place (prebuilt release mode: no Xcode, KDK or Docker)
==> Hydrated prebuilt artifacts (…) from …
==> XNU kernel (reused)
==> RAM installer
==> Desktop with the system disk sized for the macos layout; up-to-date products are reused
==> Stage 0 boot selector
==> Install bundle
Bundle: /home/you/erhai-macos/build/bundle-macos
Preview the installation (read-only), then add --erase-android to install:
  python3 tools/install --serial SERIAL --bundle /home/you/erhai-macos/build/bundle-macos --layout macos --work /path/to/private-install
```

The `Desktop` step takes longest: it downloads Apple's system files (printing progress), decrypts them and assembles the system disk inside a temporary Linux virtual machine. On failure the terminal ends with a Python error; the last `==>` line above it names the step. Running the same command again with the same output directory reuses what is finished and resumes unfinished downloads.

The bundle is in `~/erhai-macos/build/bundle-<layout>`, about 22 GiB. It holds Apple's files and the account data of this build: use it on your own computer only and do not upload or share it.

## Installation

Put the tablet in bootloader fastboot and connect it.

### Preview first

```sh
python3 tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --layout macos --work ~/erhai-macos/install-1
```

The preview writes nothing. The installer starts a read-only RAM installer environment with `fastboot boot`, checks the model, project ID, serial number and partition table over USB serial, checks that the boot firmware can compute a memory map from this tablet's device tree, and then prints:

- the current partition table;
- `Proposed layout (all Android, Linux and macOS user data will be lost):` and the table after installation;
- a series of `PLAN` lines, each a step the execution will take;
- `Read-only plan. Add --erase-android to execute this destructive installation.`;
- `Returned to fastboot without issuing storage write commands.`, with the tablet back in fastboot.

Use a new, empty directory outside the source directory for `--work`; the execution stores its backups there.

**Where the stock Android boot partitions come from**: the installer keeps a copy of stock Android's `boot_a`, `init_boot_a` and `vendor_boot_a`, needed to restore Android and by the layouts with Android. The preview must show one of these `PLAN` lines:

| `PLAN` line | Source |
| --- | --- |
| `retain current stock triplet` | The tablet has the stock partition table; the current three partitions are used |
| `installer-device android-archive` | Ubuntu is installed (`linux_rootfs` exists); the stock partitions saved by Ubuntu's switcher are used |
| `copy original host Android triplet` | The files given with `--android-backup` |

If this project has been installed on the tablet before, always add `--android-backup` pointing to `backup/android/` in the `--work` of the earlier installation, such as `--android-backup ~/erhai-macos/install-1/backup/android`. Layouts without Linux are refused without it; layouts with Linux otherwise look for the stock partitions saved by Ubuntu's switcher on the Linux partition, and if they are not there, the execution fails only at its backup step. These files must be full partition images of this tablet's stock partitions; a modified boot image is not a stock backup.

If the earlier installation's `--work` is lost, extract `boot.img`, `init_boot.img` and `vendor_boot.img` from the full update package of the same version as the Android on the tablet, rename them to `boot_a.img`, `init_boot_a.img` and `vendor_boot_a.img` in one directory, and use that as `--android-backup`; the installer checks that each file's size equals its partition's.

### Then execute

When the preview is right, execute it by adding `--erase-android`. **This erases the user data of Android, Linux and macOS.**

```sh
python3 tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --layout macos --work ~/erhai-macos/install-1 --erase-android
```

If the preview had `--android-backup`, `--android-gib` or `--linux-gib`, keep them. To start a particular system on the first boot after installation, add `--next-boot macos|linux|android` (a system of this layout); it applies once and does not change the menu default.

### What happens during installation

1. **Bundle check**: the installer first computes the SHA-256 of the bundle files; this prints nothing.
2. **Tablet check**: it reads the fastboot variables, starts the RAM installer environment, checks the tablet and reads the sensor calibration.
3. **Backup**: it downloads the partition table and the three boot partitions of slot A to `--work/backup/`, and the stock Android boot partitions to `backup/android/`.
4. **Protecting `boot_a`**: it writes the RAM installer environment to `boot_a` and reads it back. From here on any reset only starts the read-only RAM installer environment, never the old system on changed partitions.
5. **Partitioning and writing**: it erases `userdata` and `metadata` and writes `macos_esp`, `macos_nvram` and `macos`; the system disk's header block is written last. The `fastboot flash` of `macos` prints nothing until it ends; one command may take up to 30 minutes.
6. **Tablet files**: it writes this tablet's identity and sensor calibration pack to the ESP.
7. **Trial boot**: it starts the new boot image with `fastboot boot`. The tablet starts macOS once and resets itself within 180 seconds back into the RAM installer environment; the computer waits up to 300 seconds and prints nothing meanwhile.
8. **Writing `boot_a`**: only after the default system started correctly does it write `boot_a` and read back the whole partition, then prints `Installation written and boot_a verified by temporary boot + full readback. Keep the host backup.` and restarts the tablet into the default system.

The tablet restarts by itself several times. Do not unplug the cable, press keys or interrupt the command; if it was interrupted, see [Installation stopped midway](#installation-stopped-midway).

Line prefixes in the output:

| Prefix | Meaning |
| --- | --- |
| `PLAN` | In a preview, an operation the execution will perform |
| `SERIAL` | A command run in the tablet's RAM installer environment |
| `HOST` | A `fastboot` command run on the computer; its output follows |
| `WARNING` | A problem that does not stop the run |
| `NEXT` | Something you have to do next |

On an error the output ends with a Python error; the useful part is the last line, such as `ValueError: …`. Look it up under [messages](#messages).

### Partitions written

| Partition | On a fresh installation |
| --- | --- |
| `userdata`, `metadata` | Erased. `userdata` shrinks to 16 GiB or the size given with `--android-gib` |
| The space after `userdata` | Repartitioned: with Linux, `linux_rootfs` (60 GiB) and `linux_data`; then `macos_esp` (1 GiB), `macos_nvram` (8 MiB) and `macos` |
| `boot_a` | First the RAM installer environment; after the trial boot passes, the final boot image, read back in full |
| `init_boot_a`, `vendor_boot_a` | Not written. Layouts with Android require them to be stock and refuse otherwise |
| Stock bootloaders and firmware (xbl, abl, tz, hyp, aop, devcfg, uefi), Android system partitions, slot B, vbmeta, persist and calibration partitions, dtbo, recovery, misc | Not written |

## After installation

- **Boot**: the `macos` layout starts macOS directly; multi-boot layouts show the boot menu and start macOS after 5 seconds.
- **Account**: logs in automatically as `erhai`, password `yzddmr6`, an administrator. Change the password by running `passwd` in Terminal.
- **Version**: in Terminal, `sw_vers` must show `ProductVersion` `27.3` and `BuildVersion` `26C62`; `ioreg -p IODeviceTree -n chosen -r -l | grep system-firmware-version` shows this project's version and a 12-digit commit.
- **Sensors**: if the installation printed `WARNING No sensor pack was built`, automatic brightness and rotation are off. Running an [upgrade](#upgrading-with-update) once with the same bundle adds the pack; the warning prints that command.
- **Backups**: keep the whole `--work` directory and this bundle. Restoring Android and resuming an installation need them.
- **Layouts with Linux**: the Linux partitions are empty; see [Adding Ubuntu](#layouts-with-linux-adding-ubuntu).

## Upgrade

Every upgrade starts with these three steps:

1. Keep the old bundle. A build in the same output directory replaces the `bundle-<layout>` of the same name, while going back and resuming need the old one:

   ```sh
   mv ~/erhai-macos/build/bundle-macos ~/erhai-macos/bundle-macos-old
   ```

2. Update the source:

   ```sh
   git fetch origin main
   git checkout --detach origin/main
   cat VERSION
   ```

3. Build the new version as in [Building the bundle](#building-the-bundle), with the installed layout, size options and recipe.

Then, as the new version's changelog says, [upgrade with update](#upgrading-with-update) or [reinstall macOS only](#reinstalling-macos-only).

### Upgrading to 0.13.0 from 0.12.x or earlier

0.13.0 changes the system to the macOS 27.3 release (26C62), so `update` refuses with one of:

```text
The programs on the installed system volume differ from this bundle's (root_code_sha256); install anew
The installed system was built from other inputs than this bundle's (root_inputs_sha256: ...); install anew
```

macOS has to be installed once more, in one of two ways:

- [Reinstall macOS only](#reinstalling-macos-only): keeps Android, Linux and their data, erases the files and settings on macOS;
- a fresh [installation](#installation): erases the whole tablet.

Both need `--android-backup`, pointing to `backup/android/` in the `--work` of the earlier installation; see [Preview first](#preview-first). Once 0.13.0 is installed, `update` cannot take you back to 0.12.x.

### Upgrading with update

`update` replaces only boot components: `BOOT.BIN`, `VERSION` and `UniXNU.efi` on the ESP (and `Ext4Dxe.efi` with Linux), and `boot_a` when needed. It does not change the partition table, does not erase Android and does not write the system disk on the `macos` partition; your files and settings stay. It requires the new version's system disk to be the same as the installed one (same macOS version, same assembly, same size); each version's changelog says whether `update` applies.

For an upgrade only, `--update-only` on `tools/build bundle` writes `update-<layout>`, which has no system disk and works only with `update`. Put the tablet in fastboot and preview:

```sh
python3 tools/install update --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/update
```

The preview prints `Installed VERSION: …`, `Candidate VERSION: …`, `Project image: … -> …` and `boot_a: unchanged` or `boot_a: re-hook required`, and ends with `Read-only update plan. Add --execute to apply updates; the Android and macos partitions are untouched.`. An upgrade that cannot be done is refused here, with nothing written. Then execute:

```sh
python3 tools/install update --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/update --execute
```

| Content | During an upgrade |
| --- | --- |
| `BOOT.BIN`, `UniXNU.efi` on the ESP | The old ones are renamed to `BOOT.PREV.BIN` and `UniXNU.prev.efi`, then the new ones are written |
| `VERSION`, `Ext4Dxe.efi` on the ESP | Replaced |
| `boot_a` | Left alone when it matches the new bundle; otherwise the new boot image is trial-booted first and written only once the system starts, then read back in full; on failure the old `boot_a` and ESP files are restored |
| Menu configuration `EFI/UniXNU/unixnu.toml`, the tablet's identity, the sensor calibration pack | Kept; a missing sensor calibration pack is added |
| NVRAM, the system disk (with your files and settings), Android, Linux, the partition table | Not touched |

The files it replaces are first saved to `--work/update-backup/<time>/`, so the same `--work` can serve every upgrade. It ends with a line such as `ESP boot components updated. boot_a, Root and Data were not written.` and restarts the tablet into the new version.

The project's own components (graphics driver, Wi‑Fi and Bluetooth services, camera app, command-line tools, peripheral firmware) are all inside `BOOT.BIN`, so `update` replaces them too; see [Architecture](ARCHITECTURE.en.md#project-image).

**Going back**: when a new version fails to start twice in a row, the boot firmware switches to `BOOT.PREV.BIN`, the previous version, by itself. You can also run `update` again with the old bundle, but only between versions with the same system disk.

### Reinstalling macOS only

When `update` cannot be used, you can reinstall only macOS: Android and Linux stay, with their data, and the files and settings on macOS are erased. Add `--keep-android-linux` to the installation command with the installed `--layout`, and preview:

```sh
python3 tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-android-linux-macos \
  --layout android-linux-macos --work ~/erhai-macos/install-2 --keep-android-linux \
  --android-backup ~/erhai-macos/install-1/backup/android
```

The preview must show `Proposed layout (Android and Linux are kept; macOS user data will be lost):` and `PLAN GPT unchanged`, and no `erase userdata` or `erase metadata`. Then execute with `--execute` (not `--erase-android`):

```sh
python3 tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-android-linux-macos \
  --layout android-linux-macos --work ~/erhai-macos/install-2 --keep-android-linux \
  --android-backup ~/erhai-macos/install-1/backup/android --execute
```

| Content | When reinstalling macOS only |
| --- | --- |
| Partition table | Not changed |
| Android and Linux data (`userdata`, `metadata`, `linux_*`) | Kept |
| macOS system disk, ESP, NVRAM | Rewritten as in a fresh installation: **all files and settings on macOS are erased** |
| The tablet's identity and the menu configuration `EFI/UniXNU/unixnu.toml` | Read from the ESP first and written back after the ESP is rewritten |
| `boot_a` | Left alone when it already holds this bundle's boot image; otherwise trial-booted and written as by `update` |

Conditions:

- macOS is installed, and every partition the bundle implies matches the tablet exactly. If the installation used `--android-gib` or `--linux-gib`, pass the same values to both the build and the installer;
- `--layout` has Android exactly when the installed layout has it; this command does not add or remove systems;
- add `--android-backup`; see [Preview first](#preview-first);
- `--work` is a new directory.

If it stops midway, run `resume` with the same bundle and `--work`, again with `--execute`; see [Installation stopped midway](#installation-stopped-midway).

## Multi-boot

### Boot menu

Multi-boot layouts show the UniXNU boot menu at power-on and start the default system (macOS after installation) when the 5-second countdown ends. The volume keys move, the power key confirms; the menu also has `Restart`, `Power off` and `Fastboot`. The `macos` layout starts macOS directly; hold a volume key while powering on to open the menu.

In Ubuntu, `boot-switch list` shows the default system and `sudo boot-switch default macos|linux|android` changes it. The countdown is `timeout` (seconds, 0 for none) in the `[boot]` section of `EFI/UniXNU/unixnu.toml` on the ESP; to change it, mount `/dev/disk/by-partlabel/macos_esp` in Ubuntu and edit the file. Upgrades keep it. macOS cannot see this partition, so on layouts without Ubuntu the default system and the countdown cannot be changed after installation; pick a system in the menu at each start, or use `boot-switch next` below.

### Switching from a running system

In macOS or Ubuntu run:

```sh
sudo boot-switch next linux
```

Replace `linux` with `macos`, `android` or `menu` (stop in the menu). The command records a one-time boot request in the PMIC and restarts at once; with `--no-reboot` it waits for you to restart. It does not write `boot_a`. The macOS menu bar also has buttons to restart into Ubuntu or Android.

### Layouts with Linux: adding Ubuntu

The installer creates two empty partitions, `linux_rootfs` (60 GiB) and `linux_data`; this project does not supply an Ubuntu image, and an earlier Ubuntu and its data are not kept. At the end of the installation the installer prints the `NEXT` steps to add Ubuntu:

1. Prepare an Ubuntu root file system image and a data partition image for this tablet, from the [OnePlus Pad 2 Pro Ubuntu project](https://github.com/yzddmr6/onepluspad-2pro-mainline). The root file system must hold the boot files that project's switcher keeps for Ubuntu (`/var/lib/erhai/switch/ubuntu/`).
2. Mount the root file system image on the computer and install this repository's boot switch components into it; they generate `/boot/erhai/`, which the boot menu uses to start Ubuntu. `boot-switch` runs on the tablet, so build it with an arm64 cross compiler (Ubuntu package `gcc-aarch64-linux-gnu`):

   ```sh
   sudo env DESTDIR=/mnt/rootfs CC=aarch64-linux-gnu-gcc tools/boot-switch/linux/install
   ```

3. Unmount the image and, with the tablet in fastboot, erase and flash both partitions with the printed commands, for example:

   ```sh
   fastboot -s SERIAL erase linux_rootfs
   fastboot -s SERIAL -S 256M flash linux_rootfs /path/to/linux_rootfs.img
   fastboot -s SERIAL erase linux_data
   fastboot -s SERIAL -S 256M flash linux_data /path/to/linux_data.img
   ```

None of this writes `boot_a`.

### Do not take Android system updates

Once a layout with Android is installed, do not install ColorOS updates in the stock Android. A virtual A/B update writes the new system into slot A's dynamic partitions, after which the menu's Android no longer starts; later updates may also rewrite `boot_a`, and the boot menu disappears.

Do not move to ColorOS 17 either. Community reports say its bootloader cannot enter fastboot, and this project's installation, upgrades and recovery all start from fastboot; a tablet updated before its bootloader was unlocked can no longer be unlocked.

## Recovery

Nearly every recovery needs the backups the installer left on the computer. Find where the tablet stopped, then follow that section.

### Where the backups are

| Location in `--work` | Content | Use |
| --- | --- | --- |
| `backup/gpt.bin`, `backup/table.txt`, `backup/backup.json` | The partition table before installation and its record | Restoring the partition table when restoring Android |
| `backup/current/` | Slot A's `boot_a.img`, `init_boot_a.img` and `vendor_boot_a.img` before installation | Returning to the previous system while the partition table is unchanged |
| `backup/android/` | The three stock Android boot partitions | Restoring Android; `--android-backup` for later reinstallations of layouts without Linux |
| `install-state.json` | How far the installation got | `resume` after an interruption |
| `identity/IDENTITY.BIN` | The identity generated for this tablet | Record |
| `update-backup/<time>/` | The ESP files before each upgrade, and a replaced `boot_a.img` | Going back after an upgrade |

Keep the whole `--work` directory of every installation and upgrade, and the matching bundle (recovery uses its `installer.img`). These backups hold only the partition table and the boot partitions, not your files. Slot B is not a fallback.

### The tablet does not boot

When a new version fails to start twice in a row, the boot firmware first switches to the previous `BOOT.PREV.BIN`; if that fails as well, it stops in the boot menu with `failed twice in a row; automatic boot paused`. You can then choose another system or `Fastboot` in the menu. If the menu does not come up, hold the power key to force a restart, [enter fastboot](#entering-fastboot), and then:

- See the tablet's current state (read-only, writes nothing):

  ```sh
  python3 tools/install inspect --serial SERIAL --installer-image ~/erhai-macos/build/bundle-macos/installer.img
  ```

  It starts the RAM installer environment, prints the current partition table, checks the memory map and returns to fastboot.
- After an upgrade: run `update` again with the old bundle (only between versions with the same system disk).
- Back to stock Android: see [Restoring Android](#restoring-android); this erases data.
- Install again: follow [Installation](#installation) with a new `--work`; this erases data.

### Installation stopped midway

The installer stops at the first error and does not retry writes. Judge from the last output how far it got; if unsure, run `inspect` from the previous section first.

| Stage | Where the tablet is | How to return |
| --- | --- | --- |
| Preview, or execution before the first write | RAM installer environment; it returns to fastboot after 900 seconds without a command from the computer | Nothing changed. Once it is back in fastboot, `fastboot -s SERIAL reboot` returns to the previous system |
| `boot_a` holds the RAM installer environment, the partition table is unchanged | Every restart enters the RAM installer environment and then fastboot | Flash back the saved `boot_a` (commands below) |
| The partition table is changed, erasing or flashing unfinished | As above | `resume` with the same bundle and `--work` (commands below) |
| The trial boot failed | As above; `boot_a` still holds the RAM installer environment | Run `resume` once; if it fails again, [restore Android](#restoring-android) and open an issue |
| The partition table is incomplete | As above | `resume` refuses. Write no partition, keep the whole `--work` and open an issue with the installer's full output |

While the partition table is unchanged, flash back the saved `boot_a`:

```sh
fastboot -s SERIAL flash boot_a ~/erhai-macos/install-1/backup/current/boot_a.img
fastboot -s SERIAL reboot
```

Once the partition table is changed, resume with the same bundle and the same `--work`. Preview without `--erase-android` first, then execute with it; an installation that keeps Android and Linux uses `--execute`. The `resume` command the installer prints on an error can be used as is.

```sh
python3 tools/install resume --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/install-1
```

```sh
python3 tools/install resume --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/install-1 --erase-android
```

`resume` requires the tablet's partition table to equal the saved plan exactly and does only the steps not yet recorded as done. It is for new installations not yet in use, never for a system already in daily use.

**Do not erase `boot_a` yourself**: this tablet's ABL refuses `fastboot boot` (`Load Error`) when `boot_a` has no AVB footer, and the installation can then not continue.

### Restoring Android

This restores the partition table from before installation and stock Android. **It erases `userdata` and `metadata`.** With the tablet in fastboot, preview the plan first:

```sh
python3 tools/install restore-android --serial SERIAL \
  --installer-image ~/erhai-macos/build/bundle-macos/installer.img \
  --backup ~/erhai-macos/install-1/backup
```

Then execute with `--erase-android`:

```sh
python3 tools/install restore-android --serial SERIAL \
  --installer-image ~/erhai-macos/build/bundle-macos/installer.img \
  --backup ~/erhai-macos/install-1/backup --erase-android
```

For `--backup`, use `--work/backup` of the first installation, which records the partition table from before this project changed it. The installer checks that the backup belongs to this tablet and disk, restores the partition table, erases `userdata` and `metadata`, flashes the three stock boot partitions back, starts Android and prints `Original Android boot and saved GPT restored. Complete Android setup again.`. Erased Android files and earlier Linux and macOS installations cannot be recovered. The bootloader stays unlocked.

## Messages

Look up the start of the message the tool printed. When the installer fails, the terminal ends with a Python error: read its last line. Build check problems are listed one per line, starting with `  - `. For a message not listed here, keep the full output and open an issue; see [How to collect logs](FAQ.en.md#how-to-collect-logs).

When the installer fails after starting the RAM installer environment (a preview included), the tablet stays in that environment and returns to fastboot after 900 seconds without a command. Running the installer again before then stops at `HOST fastboot … getvar current-slot` and fails with `TimeoutExpired` after 120 seconds; wait for fastboot, or hold the power key to force a restart and [enter fastboot](#entering-fastboot) again.

### While building

| Message | Meaning | What to do |
| --- | --- | --- |
| `host: x86_64 Linux is required` | Not an x86_64 Linux computer | Use an x86_64 Linux computer |
| `host: Python 3.12 or newer is required` | Python is too old | Install Python 3.12 and run the build with it: `python3.12 tools/build bundle …` |
| `host: … not found (…; Debian/Ubuntu package …)` | A program is missing | Install the package named in parentheses |
| `host: tar is not GNU tar`, `host: a statically linked busybox is needed` | GNU tar or a static busybox is missing | Install `tar` and `busybox-static` |
| `host: liblzfse not found` | liblzfse is missing | Install `liblzfse1` |
| `host: Python package cryptography not found` | Python cryptography is missing | Install `python3-cryptography` |
| `host: /dev/kvm is missing or not readable and writable by this user` | KVM is not usable | Enable virtualization (Intel VT-x or AMD-V) in the firmware settings, run `sudo usermod -aG kvm $USER` and log in again |
| `input: … missing from …`, `host: docker not found`, `the Docker daemon is not usable` | These are the SDKs, KDK and Docker of a source build | Most likely `--prebuilt auto` is missing; for a real source build see the [build guide](BUILD.en.md) |
| `host: the C compiler finds no C library headers`, `host: libelf.so.1 not found` | A source build lacks compiler pieces | Install `libc6-dev` and `libelf1t64`, or use `--prebuilt auto` |
| `disk: … has N GiB free; this build needs about M GiB` | Not enough space for the output directory | Free space, or move `--output` to a larger disk |
| `project: pins/kernel-build.lock.toml [container] image must end in …` | The source was modified and no longer matches the lock file | Use an unmodified release checkout |
| `Build outside the source repository to keep Apple and stock files local` | `--output` is inside the source directory | Move it outside |
| `argument --disk-gib: invalid choice` | Only 256 and 512 are accepted | For other capacities use `--disk-sectors`; see the [build guide](BUILD.en.md) |
| `Prebuilt release does not match this repository checkout` | The source is not the version of the Release | Use the `main` branch as in [Getting the source](#getting-the-source); with modified source, do a full source build |
| `Failed to download …`, `SHA-256 mismatch downloading …`, `… is missing …` | The prebuilt archives failed to download or are incomplete | Check the network and proxy and run again; or download them by hand, see the [build guide](BUILD.en.md#prebuilt-archives) |
| `Prebuilt directory not found` | The local directory given to `--prebuilt` does not exist | Fix the path |
| `Prebuilt compliance gate failed` | The prebuilt archives' content is not what it must be | Do not use these files; open an issue |
| `…: the download keeps failing (…); run again to resume`, `…: incomplete download; run again to resume` | A download from Apple was interrupted | Run the same command again; the download resumes |
| `…: not enough free space in … for N MiB` | Not enough space to download or decrypt | Free space and run again |
| `…: no local header at …: the IPSW no longer has the pinned layout` | The file on Apple's server changed | Open an issue; the files can also be placed in `--inputs` as the [build guide](BUILD.en.md#inputs) describes |
| `set language and locale`, `desktop options require a user`, `invalid local account name`, `supply a nonempty account password` | The `[settings]` of `--recipe` are wrong | Fix them as the [build guide](BUILD.en.md#custom-account-and-files) describes |

### Before the installer starts the tablet

| Message | Meaning | What to do |
| --- | --- | --- |
| `argument action: invalid choice`, `unrecognized arguments` | The command has an option the installer does not know | The capacity options `--disk-gib` and `--disk-sectors` belong to the build only; the installer reads the actual capacity from the tablet |
| `--execute applies to update and install --keep-android-linux; …`, `update erases nothing and executes with --execute`, `--keep-android-linux applies to install, …` | The wrong execute option | A fresh installation, `resume` and `restore-android` use `--erase-android`; `update` and reinstalling macOS only use `--execute` |
| `--android-gib and --linux-gib apply to install`, `--linux-gib requires a Linux layout` | A size option in the wrong place | Give them to an installation (not `update`) only, and `--linux-gib` only with a Linux layout |
| `--next-boot … is not in layout …` | The layout does not have that system | Pick a system of the layout |
| `Only active slot A is supported` | Slot B is active | Return to slot A as described under [Tablet](#tablet) |
| `Use bootloader fastboot, not fastbootd` | The tablet is in fastbootd | `fastboot -s SERIAL reboot bootloader` |
| `Unlock the tablet before installation` | The bootloader is locked | Unlock it first |
| `TimeoutExpired` (stopped at `HOST fastboot … getvar`) | The tablet is not in fastboot, or the serial number is wrong | Check `fastboot devices` |
| `… digest differs`, `… file size differs`, `Missing …` | The bundle is damaged or incomplete | Build it again, or copy the bundle directory again |
| `Unknown bundle format`, `Expected installer bundle format 2` | The bundle and the source are different versions | Build again from this source |
| `An update bundle requires update without --installer-image` | An `--update-only` bundle was used to install | Build a full bundle without `--update-only` |
| `This user cannot open the installer USB serial port`, `ModemManager is running …` | The udev rule is missing or outdated | Install the [udev rule](#install-computer) as printed and retry |

### While checking the tablet and the bundle

| Message | Meaning | What to do |
| --- | --- | --- |
| `Installer USB serial did not appear` | The USB serial port of the installer environment did not appear within 120 seconds | Try another cable or USB port (on Linux make sure the udev rule is installed; on Windows make sure `usbipd` is not holding the device); otherwise name the port with `--port` (Linux `/dev/ttyACM0`, macOS `/dev/cu.usbmodem…`, Windows `COM4`) |
| `Multiple serial devices; select one with --port` | The computer has more than one candidate port | Name it with `--port` |
| `Wrong tablet model`, `Wrong board project ID`, `Serial port belongs to a different tablet` | Not a supported model, or `--serial` is not this tablet | Check the model and the serial number in `fastboot devices` |
| `The boot firmware cannot build a memory map from this tablet's device tree` | The boot firmware cannot handle this tablet's device tree | Nothing was written. Open an issue |
| `Only supported UFS disk geometries …`, `Protected partition N differs …`, `Unrecognized partition layout`, `Unrecognized Android allocation` and the other partition table checks | Another tool changed the partition table into one the installer does not know | Stop, do not edit the partition table yourself, and open an issue with the full output |
| `Bundle was built for a different layout` | `--layout` differs from the build | Use the layout of the build |
| `This bundle is for a N-byte macos partition; the plan gives M` | The bundle was built for another capacity or other partition sizes | Build again for this tablet: add `--disk-gib 256` on 256 GB, and pass the same `--android-gib` and `--linux-gib` as the installation |
| `android-gib must be at least 16 GiB`, `linux-gib must be at least 68 GiB`, `The macos partition needs at least 64 GiB`, `No room for …`, `The system disk store needs …` | Partition sizes out of range | Adjust `--android-gib` and `--linux-gib`, and build again with the same values |
| `boot_a holds the Android kernel, and layout … would drop it`, `boot_a has no Android kernel, and layout … would add it` | When reinstalling macOS only, the layout differs from the installed one | Use the installed layout; to add or remove Android, install afresh |
| `The ESP has no EFI/DARWIN/IDENTITY.BIN`, `The ESP holds an unreadable …` | An earlier macOS-only reinstallation stopped before it wrote the identity back | Run `resume … --execute` with that bundle and `--work` |
| `Keeping Android and Linux needs partition N …` | With this bundle, reinstalling macOS only would move a partition | Pass the `--android-gib` and `--linux-gib` of the installation and build with the same values; switch to a fresh installation only if erasing all data is acceptable |

### While writing

| Message | Meaning | What to do |
| --- | --- | --- |
| `Backup already exists; choose a new --work directory and retain the old backup` | This `--work` has been used | Use a new directory and keep the old one |
| `Reinstallation needs the original --android-backup triplet` | The tablet has no stock Android boot partitions to take | Add `--android-backup` pointing to the earlier installation's `--work/backup/android`; see [Preview first](#preview-first) |
| `Supply a full original boot_a.img in --android-backup` (or `init_boot_a`, `vendor_boot_a`) | A file is missing from `--android-backup`, or its size differs from the partition | Use full-size stock partition images |
| `boot_a holds the RAM installer that an earlier installation put there before it stopped` | An earlier installation stopped midway; `boot_a` is not stock | Use that installation's `--android-backup` as printed, or flash its `backup/current/boot_a.img` first |
| `Current boot is Linux; supply --android-backup`, `Current boot already carries Stage 0; supply --android-backup` | `boot_a` is not stock Android | Add `--android-backup` |
| `RuntimeError` right after `SERIAL installer-device android-archive` | The Linux partition has no stock Android boot partitions saved by Ubuntu's switcher | Use a new `--work` and add `--android-backup` |
| `Live init_boot_a, vendor_boot_a differ from stock Android` | Layouts with Android require these two partitions to be stock | Restore stock Android first |
| `… transfer mismatch`, `… readback mismatch`, `Incomplete … backup` | A USB transfer failed its check | Try another cable or USB port. Run again (with a new `--work`) while the partition table is unchanged, otherwise `resume` |
| `Fastboot has stale geometry for …` | fastboot still uses the old partition sizes | `fastboot -s SERIAL reboot bootloader`, then `resume` |
| `Trial boot did not return to the RAM installer within 300 s` | The trial boot did not come back to the installer environment; `boot_a` was not written | Hold the power key to force a restart, enter fastboot and run the `resume` command in the message |
| `Temporary boot of hooked boot_a did not clear the PMIC SDAM2 guard counters; boot_a was not written` | The trial boot did not reach the desktop; `boot_a` was not written | Run `resume` once; if it fails again, restore Android and open an issue |
| `boot_a readback differed from the written image` | `boot_a` read back differently after writing; the installer environment was put back into `boot_a` | Run `resume` as the `NEXT` lines say |
| `GPT verification failed`, `Written GPT differs from plan`, `Active slot changed` | The partition table or active slot is not as expected | Stop, keep `--work` and open an issue with the full output |
| `Resume requires the original tablet and bundle`, `Live GPT differs from saved plan` | `resume` got another bundle, `--work` or tablet | Use the original bundle and `--work` |
| `This installation erases userdata and metadata; resume it with --erase-android` | The wrong option to resume a fresh installation | Use `--erase-android` |
| `subprocess.CalledProcessError: … fastboot …` | A fastboot command failed; the reason is in the output above it | Check the cable and USB port, then `resume` |
| `WARNING No sensor pack was built` | The sensor calibration could not be read; installation goes on | Run `update` once with the same bundle after installation |

### While upgrading

| Message | Meaning | What to do |
| --- | --- | --- |
| `The installed system was built from other inputs than this bundle's (root_inputs_sha256 …); install anew` | The new version changed the system disk (as 0.12.x to 0.13.0 does) | [Reinstall macOS only](#reinstalling-macos-only) or install afresh |
| `The programs on the installed system volume differ from this bundle's (root_code_sha256); install anew` | As above | As above |
| `The installed system disk has another size than this bundle's; install anew`, `macos partition size differs from bundle` | The bundle's size options differ from the installation's | Build again with the `--disk-gib`, `--android-gib` and `--linux-gib` of the installation |
| `Linux presence differs from bundle layout` | The layout differs from the installed one | Build again with the installed layout |
| `The ESP has no readable VERSION`, `Missing typed macOS partitions` | No recognisable installation of this project on the tablet | Install afresh |
| `boot_a does not carry the unified Stage 0 boot image; reinstall with a full bundle` | A very early version is installed | Install afresh |
| `Temporary boot of updated boot_a did not clear the PMIC SDAM2 guard counters; original boot_a and ESP updates were rolled back` | The new boot image did not reach the desktop; everything was restored | Nothing changed. Open an issue |
| `Trial boot of updated boot_a did not return to the RAM installer within 300 s` | The trial boot did not come back | Force a restart into fastboot and flash back the saved `boot_a` named in the message, or run `update` again |
| `Updated boot_a readback mismatch; restored original boot_a and ESP files` | `boot_a` read back differently and was restored | Check the cable and run `update` again |

### While restoring

| Message | Meaning | What to do |
| --- | --- | --- |
| `Backup belongs to a different tablet or disk` | The backup is not this tablet's | Use this tablet's backup |
| `GPT backup differs from saved record`, `Original Android triplet backup differs` | Backup files were changed or damaged | Use an intact backup |
| `Protected partitions differ from backup` | The stock partitions differ from the time of the backup | Stop and open an issue |
| `Restored GPT is invalid`, `Restored GPT differs` | The restored partition table failed its check | Stop, keep the backup and open an issue |
