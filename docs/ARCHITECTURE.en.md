<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Architecture

[中文](ARCHITECTURE.md)

```text
Linux host
│  Inputs: macOS, SDKs and KDK obtained from Apple, plus this repository
│
├─▶ tools/build    builds the bundle (personal use only, not redistributable)
└─▶ tools/install  writes the macOS partitions over USB
                       │
                       ▼
OnePlus Pad 2 Pro starts
│  Stock bootloaders (XBL → ABL, unlocked, unmodified); the stock Gunyah hypervisor stays at EL2
│
└─▶ boot_a Stage 0
     ├─▶ Stock Android kernel (layouts with Android, via request or charger/recovery mode)
     └─▶ Board UEFI → UniXNU boot menu on macos_esp (UniXNU.efi)
          ├─▶ Ubuntu: loads kernel from linux_rootfs via Ext4Dxe with live FDT transplant
          └─▶ macOS: DarwinBoot reads BOOT.BIN from the ESP
               └─▶ XNU kernel: Apple's open-source kernel plus this project's patches, at EL1
                    └─▶ Native drivers: display, GPU, storage, touch, stylus, keyboard, Wi‑Fi, audio, sensors, power, cameras
                         └─▶ macOS desktop

Partitions: Android (16 GiB) │ Linux (optional) │ macOS: ESP · system volume · Data
```

## Repository layout and where changes go

The stock boot chain (XBL / TZ / Gunyah → unlocked ABL) stays unmodified; Gunyah stays at EL2, so this system runs a 4 KiB-page XNU kernel built from published source at EL1. Each layer and type of change belongs in one place:

| Layer / change | Location | Boundary and notes |
| --- | --- | --- |
| Board UEFI and boot menu | `firmware/` | Board UEFI patches and the `UniXNU.efi` boot manager; stock XBL/TZ/Gunyah/ABL are untouched |
| Bootloader and device tree | `boot/` | Stage 0, DarwinBoot and Apple device-tree generation from board parameters |
| Board parameters | `boards/<board>/board.toml` | Single source of truth for fixed addresses, GPIOs, buses, voltages and timings; never constants in shared code |
| XNU kernel (EL1, 4 KiB pages) | `kernel/patches/<xnu version>/` | One patch per change and one line in its `series` |
| SoC drivers and shared infrastructure | `drivers/soc/`, `drivers/common/` | `drivers/soc/` depends only on SM8750; cross-driver shared helpers live in `drivers/common/` |
| Board-specific device drivers | `drivers/board/<board>/` | Drivers for parts present on one board only |
| macOS userland and project image | `userland/`, `image/` | Userland tools, graphics stack patches and the read-only project overlay image |
| External inputs and host tooling | `pins/`, `tools/` | New external inputs go in `pins/` with URL, version and SHA-256; build, install and check scripts live in `tools/` |

Hardware addresses, timings and power sequences follow this tablet's mainline Linux drivers and device tree as readable specifications, without carrying over vendor or Android software limits.

## Boot modes

| Mode | Entry | Use |
| --- | --- | --- |
| Temporary boot | `fastboot boot` from a computer | Development and testing; no boot partition is written |
| Single boot (`macos`) | Stage 0 + UEFI entry from `tools/boot-hook.py --no-android` in `boot_a` | Starts macOS by default; hold a Volume key at power-on to open the UniXNU menu |
| Multi-boot (`android-macos`, `linux-macos`, `android-linux-macos`) | Stage 0 entry from `tools/boot-hook.py` in `boot_a`, `UniXNU.efi` on the ESP | Unified boot menu switches across installed systems by default, `boot-switch next` or keys |

An unlocked bootloader, dedicated macOS partitions and locally built payloads are required; the small boot image alone is insufficient. The [build guide](BUILD.en.md) covers dependencies and system volume construction; start with the [installation guide](INSTALL.en.md) for a first installation.

### Temporary boot

With the tablet in fastboot, run on the computer:

```sh
fastboot -s DEVICE_SERIAL boot /path/to/macos-boot.img
```

The default development configuration resets after five minutes, returning to the installed system. The read-only configuration uses temporary Data; `--persistent-data` saves Data in the dedicated `macos_data` partition. With `--esp`, firmware reads `EFI/DARWIN/BOOT.BIN` from `macos_esp`.

### Stage 0 and unified boot manager

On the host, the installer builds `boot_a` with `tools/boot-hook.py` (`--android` preserves the stock Android v4 GKI kernel in place on layouts with Android; `--no-android` builds a standalone Stage 0 image), verifies a healthy default boot via `fastboot boot` first, and writes `boot_a` once. Everyday OS switching and upgrades never rewrite `boot_a`.

At power-on ABL enters Stage 0 (`boot/stage0/`): charger and recovery modes jump straight to the stock kernel when Android is present; otherwise Stage 0 checks the retained CVP mailbox (`0x9cb00000`) and SPMI volume keys and enters embedded UEFI and `EFI/UniXNU/UniXNU.efi` on `macos_esp`. `UniXNU.efi` reads `EFI/UniXNU/unixnu.toml`: macOS boots from `EFI/DARWIN/BOOT.BIN`, Linux loads `/boot/erhai/` from `linux_rootfs` via `Ext4Dxe.efi` with live FDT calibration/memory transplant, and Android boots via Stage 0 on the next warm reset. Both macOS and Ubuntu support `boot-switch next` for a one-shot target; Ubuntu also provides `boot-switch list` and `boot-switch default` (`macos_esp` is read-only under macOS, which provides only `next` and `clear-attempts`).

### Boot guard and fallback

The continuing system is built with `--reset-after 0` and watched by both the kernel boot guard and Stage 0 attempt counter: if WindowServer has not executed 180 seconds after power-on, the kernel resets; once the desktop is up, `org.erhai.boot-healthy` runs `boot-switch clear-attempts`. After repeated unconfirmed boots, `UniXNU.efi` automatically prefers `BOOT.PREV.BIN` and `UniXNU.prev.efi` and pauses on the menu. Builds without `--reset-after 0` reset after 300 seconds by default.

## Storage

Internal storage uses three dedicated partitions:

| Partition | Type | Contents |
| --- | --- | --- |
| `macos_esp` | EFI System, FAT32, 1 GiB | `EFI/DARWIN/BOOT.BIN`, `VERSION`, plus other firmware and this tablet's calibration files |
| `macos_root` | Apple APFS | System volume (OS and SystemOS), at least 48 GiB (`macos_root_gib` in `boards/erhai/board.toml`) |
| `macos_data` | Apple APFS type | Data overlay; its initial contents are the Data seed inside `BOOT.BIN`, expanded by the driver |

`BOOT.BIN` holds the kernel collection, the Apple device tree, the Data seed, the project image and the trust cache. The project image carries the project's own components and is shown read-only over the project's own directories at boot, so they are replaced together when an upgrade replaces `BOOT.BIN`; see [building](BUILD.en.md#complete-desktop-build). UEFI identifies the read-only window by GPT type and the `macos_esp` name and reads `BOOT.BIN` from it.

See [Contributing: Sources, data and storage](../CONTRIBUTING.en.md#sources-data-and-storage) for storage write rules, and [Installation](INSTALL.en.md#preparation) for the four partition layouts and untouched stock partitions. Build outputs contain locally acquired Apple and stock components and are not distributed with the source.

## How each subsystem is implemented

| Subsystem | Reference | Implementation | Code |
| --- | --- | --- | --- |
| CPU, memory and thermal | macOS: XNU, `IOPlatformExpert`; Linux: `scmi-cpufreq`, `tsens-v2`, `qcom-spmi-adc5-gen3` | All eight CPU cores enabled; usable memory follows the target memory map, about 14.8 GiB on the 16 GB model (read from this tablet before building); PianoThermal reads hardware temperatures, scales frequency with load and keeps thermal protection | `kernel/`, `boot/darwin/`, `drivers/soc/thermal/` |
| System root volume | macOS: `IOBlockStorageDevice`; Linux: `ufs-qcom` | macOS is read from internal UFS storage | `drivers/soc/ufs/`, `drivers/common/ramblock/` |
| Display and graphics | macOS: Metal; Linux: `drm/msm`, Turnip | Rendered by the Adreno 830 GPU (Turnip) with native DPU zero-copy flips and neutral PCC color matrix; measured panel scan rate about 119.876 Hz (not an application frame-rate claim) | `drivers/soc/gpu/`, `drivers/soc/display/`, `userland/turnip/`, `userland/metal/` |
| Applications | macOS: XNU, AppKit | Command-line programs and AppKit graphical apps, including ad-hoc signed applications | `kernel/`, `image/` |
| Touchscreen | macOS: `IOHIDDevice`; Linux: `nt36536` | Controller initialization, firmware communication, native multi-touch HID input and the automatic `erhai-osk` on-screen keyboard | `drivers/board/erhai/touch/`, `userland/osk/` |
| Active pen | macOS: `IOHIDDevice`; Linux: `nt36536` | HID pen input, pressure, tilt and scan controls | `drivers/board/erhai/touch/`, `userland/stylus/` |
| Keyboard cover | macOS: `IOHIDDevice`; Linux: `oneplus-pogo-keyboard`, `hid-magicmouse` | Keyboard, media keys, Caps state synchronization and sleep quiescing; the cover MCU's touchpad switch is turned on at each control session; a separate HID child delivers five absolute slots and mechanical clicks in MT2 USB format through AppleMultitouchTrackpadHIDEventDriver and AppleMultitouchDevice to WindowServer for gesture recognition | `drivers/board/erhai/keyboard/` |
| Wi‑Fi | macOS: CoreWLAN; Linux: `ath12k` | PianoWifi, WCN7860 firmware, supplicant, desktop toggle and CoreWLAN join program; 5 GHz WPA2, association through the system interface, DHCP, DNS and HTTPS access | `drivers/soc/wifi/`, `userland/wifi-services/` |
| Bluetooth | macOS: `IOBluetooth`; Linux: `hci_qca` | WCN7860 firmware loaded from the stock `bluetooth_a` partition, connected through an in-kernel POSIX H4 UART compatibility shim to stock `BlueTool` and `bluetoothd` (Classic and BLE discovery, pairing and A2DP audio transport) | `drivers/soc/bluetooth/`, `userland/bt-probe/` |
| Sound | macOS: CoreAudio; Linux: `qdsp6`, `aw88261`, `wcd939x` | Native system audio output, six AW88261 amplifiers; ADSP firmware loaded read-only from the stock `modem_a` partition; WCD9390 dual microphones with 48 kHz stereo recording | `drivers/soc/adsp/`, `drivers/soc/audio/`, `drivers/soc/audio-output/`, `drivers/soc/audio-input/` |
| Battery and charging | macOS: `IOPMPowerSource`; Linux: `qcom_battmgr`, `sc8547a` | System battery level, external power connection and net charging/discharging state; a charging path chosen by source: the stock SUPERVOOC charger and PPS charge directly through the two SC8547A charge pumps, standard PD and QC at a fixed 9 V, back to 5 V with a backoff when a path fails; cell supervision: full and recharge detection, charge voltage and current by temperature, over-voltage stop; the system stays awake while it charges | `drivers/soc/power/`, `drivers/soc/adsp/` |
| Backlight | Linux: `ktz8866` | System brightness control, synchronized dual backlights (two KTZ8868) and display off/on | `drivers/board/erhai/backlight/` |
| Sensors (auto-brightness and auto-rotation) | macOS: `IOHIDEventService` | Ambient-light sensor exposed as a native HID event service to CoreBrightness for automatic brightness; accelerometer-driven four-edge screen rotation with synchronized touch coordinate mapping | `drivers/soc/sensors/`, `drivers/soc/adsp/` |
| Sleep and wake | macOS: `IOPMrootDomain`; Linux: `pm8941-pwrkey` | `s2idle` system sleep with power-key, hall-lid and timer wake, plus automatic Wi‑Fi rejoin | `kernel/`, `drivers/board/erhai/input/`, `drivers/soc/power/` |
| USB-C | macOS: `IOUSBHostFamily`; Linux: `ucsi_glink`, `dwc3` | Type-C UCSI role notifications and xHCI host controller loan/return switching; CDC-NCM networking and kernel logs are on by default, while the USB root shell, input injection and `erhai-bt-probe` require `--development`, see [Security](../SECURITY.en.md) | `drivers/soc/usb/`, `drivers/soc/power/`, `userland/usb-shell/` |
| Video decoding | macOS: VideoToolbox; Linux: `qcom/iris` | Iris VPU 3.5 driver attached to VideoToolbox by default, H.264 and HEVC up to 1080p; higher resolutions, VP9, AV1 and Chrome 158 or earlier decode in software; `piano-video-vt=0` returns to software decoding throughout | `drivers/soc/video/` |
| External displays | Linux: `drm/msm/dp`, `phy-qcom-qmp-combo` | USB-C port state is available; actual DP link training and external scanout remain unimplemented | `drivers/soc/dp/` |
| Cameras | macOS: AVFoundation; Linux: `qcom/camss`, `sc1300cs`, `sc820cs` | Fixed-focus front/rear PNG capture through `ErhaiCamera.app` / `erhai-camera`; autofocus, recording and system-wide camera interfaces are not provided | `drivers/soc/camera/`, `userland/camera/` |
| Torch | Linux: `leds-qcom-flash` | Rear four-channel on/off, 400 mA by default and up to 1000 mA; controlled with the `piano-torch` command | `drivers/soc/torch/`, `userland/torch/` |

### PMIC power-on and reset history

After boot, `ioreg -r -c PianoThermal -l -w0 | grep pmic-pon-log` shows the PMK8550 FIFO captured at driver startup. The driver checks the capacity of each declared SDAM through its read-only SPMI observer before reading the FIFO. The first line gives the retained record count, FIFO capacity and next-write cursor. Each nonzero record has a numbered entry, oldest first. Supported power-on triggers, reset triggers, reset types and faults have descriptions. Other events show all four bytes in wire order, for example `#0 raw=0x00100040`. The last line gives up to eight recent raw records. A full FIFO may have overwritten older history. An undersized SDAM, changed cursor or failed read produces an error string in place of the snapshot.

Compare snapshots from before a shutdown and after the next boot. For example, reset type `SHUTDOWN` followed by PON trigger `RTC_ALARM` identifies the PMIC-reported sequence. `PS_HOLD` identifies a signal, and its event field distinguishes a reset trigger from a power-on trigger. The register layout and event codes follow the [OnePlus driver](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8750/blob/fe7332c9b344a4000a3fc92bb72dcac76c4d7bc5/drivers/soc/qcom/pmic-pon-log.c).

## Where the names come from

The OnePlus Pad 2 Pro's codename is `erhai`; drivers and tools written by this project use the `Erhai` / `erhai-` prefix.

Many drivers and boot arguments start with `Piano` / `piano-` (for example PianoVideo, PianoA830, `piano-video=6`, `kern.piano_bootargs`). They come from Leo Zhang's [UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro); piano is the codename of the Xiaomi Pad 8 Pro, which uses the same Snapdragon 8 Elite (SM8750) as the OnePlus Pad 2 Pro. These drivers are built from the pinned upstream sources plus this project's patches, so they keep the upstream names and can keep taking upstream fixes. The name does not mean they are specific to the Xiaomi tablet. Sources and licences are in [NOTICE](../NOTICE).
