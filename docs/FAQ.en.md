<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Frequently asked questions

[中文](FAQ.md)

## Which devices are supported

Versions of the OnePlus Pad 2 Pro (OPD2413):

| Version | Installable |
| --- | --- |
| 16 GB + 512 GB | Yes |
| 12 GB + 512 GB | Yes |
| 8 GB + 256 GB, 12 GB + 256 GB | Not yet |

The amount of RAM does not matter: the bundle is built from this tablet's own memory layout, and the installer checks it again before writing. Storage is limited to 512 GB for now: the installer plans the 512 GB partition layout and refuses other capacities before writing anything. The international OnePlus Pad 3 is a different model and is not supported yet.

The bootloader must be unlocked. The installer checks the model and project ID and refuses other devices. Do not run it on other devices.

Other SM8750 devices cannot be installed directly either. The code keeps the chip's common parts separate from each board's parts; porting to another device means writing that board's parameters and drivers; see [architecture](ARCHITECTURE.en.md) and [contributing](../CONTRIBUTING.en.md).

## Will it erase my data, and can I go back to Android

It erases your data. Installation repartitions the tablet: Android's `userdata` shrinks to 16 GiB and is erased in all four layouts, `metadata` is erased, and the space after it is divided for macOS (with half given to Linux on `linux-macos` and `android-linux-macos`), so all Android, Linux and macOS user data is lost. The stock bootloaders and firmware, Android system partitions, slot B, vbmeta, persist and calibration partitions are untouched; the full list is in [preparation](INSTALL.en.md#preparation). The installer backs up only the partition table and boot partitions, not your files, so back up yourself first.

You can go back. Before writing, the installer saves the partition table from before installation and the three stock Android boot partitions to `--work/backup/` on the computer. `tools/install restore-android` uses them to restore the partition table and stock Android, erasing `userdata` and `metadata` once more; erased Android files and earlier Linux or macOS file systems cannot be recovered. For this, keep the whole `--work` directory and the bundle, and keep the bootloader unlocked. The steps are in [restore Android](INSTALL.en.md#restore-android).

## Why do I have to build it myself instead of downloading it

The build outputs (`BOOT.BIN`, the kernel collection, the system volumes and the bundles) must not be distributed:

- They contain Apple files. You obtain the macOS system files, the SDKs and the Kernel Debug Kit from Apple yourself, under Apple's software license agreements; this repository neither contains nor distributes Apple files, and whether your use complies with Apple's licenses is for you to confirm.
- They link together code under incompatible licenses. Several drivers taken from Linux are GPL-2.0-only; compiled into the kernel collection, they are linked with the APSL-2.0 XNU kernel and Apple's own kernel extensions, and such a combination cannot be redistributed. The files are listed in [NOTICE](../NOTICE).
- A bundle is built for one tablet's memory map, and installation and upgrades compare it with the tablet's actual memory map and refuse a mismatch.

So this repository distributes only source code and model-wide stock firmware; everyone builds on their own computer for their own tablet; the requirements are under [preparation](INSTALL.en.md#preparation).

## Can I use the App Store and iCloud

No. Apple Account, iCloud, the App Store and FileVault all depend on a Mac's security chip and Apple's secure boot. This tablet has no Apple security chip, and its kernel is compiled by this project; see [security](../SECURITY.en.md). None of them work.

Online system updates do not work either: the system is assembled on your computer from a fixed macOS version. Once this project supports a newer macOS version, changing versions needs a new installation; an [upgrade](INSTALL.en.md#upgrade) only updates this project's own components.

You can install apps by downloading their arm64 versions from the developers' websites, including apps with only an ad-hoc signature. x86 apps do not run.

## What are the default account and password

The account is `erhai` with the password `yzddmr6`, and it is an administrator. Setup Assistant is skipped at first boot and the account logs in to the desktop automatically.

Please change this password after installation by running `passwd` in Terminal. You can also supply your own account settings at build time with `--recipe /path/to/private.toml`; see [building](BUILD.en.md#complete-desktop-build). The build output contains account data; keep it on your own computer.

## How do I rescue a broken installation

On an error the installer stops and does not retry writes, and before writing it has already backed up the partition table and boot partitions to `--work` on the computer. Depending on how the tablet looks now:

- **No response at all**: hold the power key to force a restart, then enter fastboot as described in [preparation](INSTALL.en.md#preparation).
- **Not sure where it stopped**: in fastboot, run the read-only `tools/install inspect`; it prints the current partition table without writing; see [the tablet does not boot](INSTALL.en.md#the-tablet-does-not-boot).
- **Installation stopped midway**: if the partition table has not changed, flash the saved `boot_a` back to return to the previous system; if it has been written, run `resume` with the same bundle and the same `--work`; if it was not completely written, write nothing more and follow [installation stopped midway](INSTALL.en.md#installation-stopped-midway).
- **Installed but does not reach the desktop**: the boot guard resets the tablet 180 seconds after power-on; after two consecutive unconfirmed boots, `UniXNU.efi` automatically tries `BOOT.PREV.BIN` and `UniXNU.prev.efi` and pauses on the menu (you can also hold a Volume key at power-on to open the menu and pick `Fastboot` or another OS). For a problem right after an upgrade, you can also run `update` once more with the old bundle to go back to the old version.
- **You want stock Android back**: run `restore-android`; see [restore Android](INSTALL.en.md#restore-android).

If you cannot solve it, keep the whole `--work` directory and open an issue with the installer's complete output; see [how to collect logs](#how-to-collect-logs).

## What does not work, and what are the limitations

Not available:

- Apple Account, iCloud, the App Store and online system updates; see [above](#can-i-use-the-app-store-and-icloud) for why;
- FileVault disk encryption;
- x86 apps.

Known limitations:

- The installer supports only the 512 GB model.
- 4K video, VP9 and AV1 video and the aerial lock-screen wallpaper are decoded in software and use a lot of power; see [the next question](#why-4k-video-and-the-aerial-lock-screen-use-so-much-power).

Planned, roughly in this order, with no promised version: deep standby; external displays and charging the pen; hardware decoding for 4K, VP9 and AV1 video.

## Why 4K video and the aerial lock screen use so much power

H.264 and HEVC video up to 1080p is decoded in hardware. 4K video, VP9 and AV1 video, and video in Chrome 158 or earlier are still decoded in software by the CPU and use more power than on native macOS.

The aerial lock-screen wallpaper is a 4K HEVC video, also decoded in software. To save power, choose a still picture as the wallpaper in System Settings and do not pick an aerial screen saver.

## Which settings differ from native macOS

Only what had to change:

| Setting | Here | Why |
| --- | --- | --- |
| Setup Assistant, Keyboard Setup Assistant | Skipped | So the tablet is usable straight after installation |
| Language, input sources | Simplified Chinese, with Pinyin – Simplified added (ABC stays selected) | Setup Assistant, where you would pick a language, is skipped, so Chinese is the default; change it in System Settings → General → Language & Region and Keyboard → Text Input |
| Automatic login as `erhai`, administrator | On | Same as above |
| SecureToken for the account | Not enabled | The tablet has no Apple security chip; with it enabled the password cannot be changed |
| Lock delay | One extra system profile setting | Without a security chip the system locks the moment the screen turns off; with this setting, locking follows the native delay |
| Background services watchdogd, PerfPowerServices, AppSSODaemon, cryptexd, apsd, msrpc.* | Off | The hardware or services they need are not on this tablet; left on they only keep failing |
| Default media routing service audiomxd | System default | Safari asks it for the default media route when playing video with an audio track |

The wallpaper, screen saver, password on wake and Spotlight are the same as on native macOS. Security differences are described in [security](../SECURITY.en.md).

## How to check the version

- In Terminal, run `ioreg -p IODeviceTree -n chosen -r -l`: `system-firmware-version` is the project version and 12-character commit, `firmware-version` the pinned DarwinBoot and UEFI commits.
- `uname -v` shows the kernel's project version and author. The project's kexts and the camera app also carry the project version and copyright in their Info.plist.
- `VERSION` in `/Library/Application Support/onepluspad-2pro-macos/` records the project version, commit and UTC build date; the same directory holds the notices and licenses of the project and its components (`NOTICE`, `LICENSE`, `LICENSES`, `components`). Like the project's apps and tools, this directory is in `BOOT.BIN` and is replaced by upgrades; to check the kernel actually loaded, use the two items above.

The project version has a single source, `VERSION` at the source root; the commit is the repository's Git commit at build time and does not cover uncommitted local changes. Set `SOURCE_DATE_EPOCH` at build time to fix the build date.

## How to collect logs

When you open an issue, include the version, the installation layout (`--layout`), the steps to reproduce and the relevant logs:

- **Version**: run `ioreg -p IODeviceTree -n chosen -r -l` in Terminal and copy the `system-firmware-version` line, or attach the contents of `/Library/Application Support/onepluspad-2pro-macos/VERSION`.
- **System log**: soon after the problem, run `log show --last 10m --style compact > ~/Desktop/system-log.txt` and attach the file.
- **App crashes**: crash reports are in `/Library/Logs/DiagnosticReports` and `~/Library/Logs/DiagnosticReports`.
- **Kernel log**: `sudo dmesg > ~/Desktop/kernel-log.txt`.
- **Installation or upgrade errors**: attach the complete terminal output of `tools/install`. Do not attach the backup files in `--work`.

Remove personal information such as serial numbers, Wi‑Fi network names and account names before attaching. Do not report security problems in public issues; see [security](../SECURITY.en.md).

## Where the bundled stock firmware comes from and what rights apply

The repository carries some stock files, in `firmware/vendor/erhai/` and elsewhere: the UEFI configuration, Adreno GPU firmware, Iris VPU video firmware, WCN7860 Wi‑Fi firmware, touch firmware, amplifier and sensor configuration, and the panel brightness configuration. They are taken unchanged from the official OnePlus Pad 2 Pro full update `OPD2413_11.C.34_1340_202607031844`; the source partition, member path and SHA-256 of every file are in [pins/stock-license-status.lock.toml](../pins/stock-license-status.lock.toml), together with the update's SHA-256 as `archive_sha256`.

These files are marked `LicenseRef-OnePlus-C34-Stock`. It records provenance only; it is not a license and grants no rights: the files remain the property of OnePlus, Qualcomm and their licensors, and their original terms apply. We found no license permitting redistribution, and knowing the source and hashes does not establish permission to redistribute. Adreno's `gen80000_gmu.bin` is additionally covered by Qualcomm's license distributed with linux-firmware, `LicenseRef-LICENSE.qcom`.

They are bundled because these files are identical on every OnePlus Pad 2 Pro, so users do not have to download the whole update and extract them. Per-device calibration, identity data and credentials are not in the repository; the installer reads them on your tablet. A rights holder who objects can open an issue asking for removal, and the files will be removed; they remain available in the update named above. The full text is in [LICENSES/LicenseRef-OnePlus-C34-Stock.txt](../LICENSES/LicenseRef-OnePlus-C34-Stock.txt).
