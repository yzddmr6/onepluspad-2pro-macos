<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Building on x86_64 Linux

[中文](BUILD.md)

Installation, upgrades and recovery are in [installation](INSTALL.en.md). SDK `settings_sha256` checks only `SDKSettings.json`, not the entire SDK; acquisition sources are the Apple Developer Downloads pages in the lockfile.

Run `tools/build` from the clone on x86_64 Linux. The host needs Python 3.12+, Git, GNU patch, GNU tar, cpio, dpkg-deb, make, a C compiler and gcc-13, a static busybox, x86_64 QEMU with read and write access to `/dev/kvm`, mtools, the libelf runtime, and a Docker daemon this user can reach that starts containers with SYS_ADMIN, SYS_PTRACE and `seccomp=unconfined` (the Apple linker container; rootless Docker and Podman may refuse). Docker refuses more CPUs than the host has, and several build containers request 8, so the host needs at least 8 CPUs. On Ubuntu 24.04: `sudo apt install git patch tar cpio dpkg make gcc gcc-13 busybox-static qemu-system-x86 mtools libelf1t64 python3-cryptography liblzfse1 docker.io fastboot`. `tools/build bundle` checks all of this, the disk space and the Apple inputs before its first step and lists every problem at once. Keep the input and output directories outside the repository. The kernel, drivers and board firmware compile in a local x86_64 container built from a fixed Ubuntu snapshot. Allow about 8 GiB of working space for a boot image with cached sources. System volumes require additional space for the Apple inputs and root image. Install the Python cryptography package for IPSW downloads and liblzfse when decrypting AEA members. Build products (kernel, drivers, kernel collection, system volumes, Data seed, project image, trust caches and similar) are cached by content hash under `products/` in the input directory, shared across output directories, keeping the two most recent entries per kind; use a fresh output directory after changing a source or pin, and unchanged parts are restored from the cache.

## Target memory map

Collect the ABL device tree from Ubuntu on the specific tablet. Pipe it into the host extractor to keep only physical DDR banks, HLOS memory grants and reserved intersections. The resulting JSON contains no serial number, calibration data or boot identity.

```sh
ssh user@tablet 'sudo -n cat /sys/firmware/fdt' | \
  python3 tools/erhai-memory.py --fdt /dev/stdin --output /path/to/inputs/erhai-memory.json
```

Without Ubuntu on the tablet, `tools/build bundle --serial DEVICE_SERIAL` reads it through the RAM installer, read-only; see [Standalone installer and bundle](#standalone-installer-and-bundle). The `firmware`, `boot`, `desktop` and `bundle` targets use this file by default. Use `--memory-map /path/to/map.json` to select another saved map from the same tablet. Collect a separate map for each RAM variant. Firmware and XNU put the collection in the first high grant, exclude its holes, and reclaim eligible low pages after the EFI handoff. The final EFI map preserves runtime and active device buffers. The kernel counts outside pages once they enter the VM. The bundle records a digest of the memory map it was built with; installation and update compare it with the tablet's actual map before writing and refuse on a mismatch. Tablets with the same memory map can share one bundle (identity is generated per tablet at installation); a different memory map requires rebuilding.

## Complete desktop build

To produce an install bundle, run [`tools/build bundle`](#standalone-installer-and-bundle) instead; it includes this step. After placing the inputs below, run one command from this clone. Use a fresh output directory and a Linux filesystem that supports sparse files. The build stages sources, compilers, firmware, graphics libraries, APFS volumes and the boot image locally. Allow about 70 GiB of free working space in addition to input archives and Docker images.

```sh
tools/build desktop --inputs /path/to/inputs --output /path/to/build --persistent-data
```

The results are `boot-persistent.img`, `desktop/volumes/root.img` for the dedicated system partition, `desktop/volumes/scratch-data.img` for initial Data and the project image `desktop/volumes/scratch-project.img`. The boot image embeds this packed seed, the project image (the project's own components, shown read-only over the project's own directories at boot) and their matching `graphics.trustcache`. The persistent variant compiles a separate UFS driver with Data writes enabled and selects the matching boot arguments. The driver accepts the Apple APFS type and the board's `macos_data` partition. Omit `--persistent-data` for `boot.img` with volatile Data and a read-only UFS driver.

The default profile logs in automatically to the default account (see the [FAQ](FAQ.en.md#what-are-the-default-account-and-password)) and skips Setup Assistant, so the tablet starts straight into the desktop. To supply account options or additional files, pass `--recipe /path/to/private.toml`. The output contains account data and locally assembled Apple and vendor components. Keep it private. The build creates files on the host and performs no device operations.

## Load the desktop from the ESP

Pass `--reset-after 0` to `boot` or `desktop` for continuous operation with the boot guard (for the default 300-second reset and automatic fallback, see [Boot guard and fallback](ARCHITECTURE.en.md#boot-guard-and-fallback)).

```sh
tools/build desktop --inputs /path/to/inputs --output /path/to/build --esp --persistent-data --reset-after 0
```

This produces `boot-esp-persistent.img` and a separate `BOOT.BIN`. The boot image contains the shim, board UEFI and ABL device tree. The bundle contains the KC, Apple device tree, Data seed, project image and trust cache. Omitting `--persistent-data` produces `boot-esp.img`. The `boot` target also accepts `--esp` with an existing seed, project image and trust cache. Both Data variants write the selected payload to `BOOT.BIN` in the output directory.

The ESP firmware uses its own `firmware-esp/` build tree and `erhai-esp.fd` output. An existing output directory can supply the kernel, matching collection, graphics and system volumes. The UFS reader sources are in `firmware/ufs-loader/`. UEFI identifies the read-only window by its ESP type GUID and `macos_esp` GPT name and opens `EFI/DARWIN/BOOT.BIN` on FAT32.

To build a local FAT32 partition image, install mtools and set the ESP start and length from the target device's existing GPT, both in 4096-byte blocks. The tool reads back the bundle from the completed image and verifies its SHA-256.

```sh
tools/esp-image /path/to/build/BOOT.BIN /path/to/build/esp.fat \
  --first-lba "$esp_first_lba" --blocks "$esp_blocks"
```

## Inputs

The clone includes the C.34 UEFI configuration, four Adreno files, six WCN7860 files, the NT36536 touch firmware and the Iris VPU video decode firmware under `firmware/vendor/erhai/`. The build verifies the thirteen files against their pins. Their source partitions, original paths and SHA-256 hashes are in the [firmware manifest](../pins/vendor-firmware.lock.toml). To recover the UEFI configuration and GPU firmware among them from the tablet, see [reproduce the bundled stock firmware](#reproduce-the-bundled-stock-firmware).

Put the local files in the directory passed to `--inputs`. The build downloads the remaining fixed dependencies as needed. Versions, URLs, names and SHA-256 values are in `pins/kernel-build.lock.toml`, `pins/apple.lock.toml` and `pins/firmware.lock.toml`.

| Path under the input directory | Source and use |
|---|---|
| `iPhoneOS26.5.sdk/` | The iPhoneOS SDK in Xcode 26.5, under `Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/`. Needed for XNU. On Linux, extract it from the `.xip` with `tools/apple-sdk` ([below](#apple-sdks-on-linux)). |
| `MacOSX26.1.sdk/` | The macOS SDK in Xcode 26.1, under `Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/`. Needed for kernel extensions and the desktop programs. On Linux, extract it with `tools/apple-sdk`; when copying from a Mac, copy the SDK contents and preserve internal symbolic links. |
| `Kernel_Debug_Kit_26.5.2_build_25F84.dmg` | Matching KDK from Apple Developer Downloads (sign-in required). Put the `.dmg` here unchanged: the build reads it on Linux itself and checks its SHA-256. |
| `erhai-memory.json` | This tablet's memory map, see [above](#target-memory-map). |
| `CLTools-052-59890.pkg` | Optional local copy of the pinned Apple Command Line Tools package. The build extracts its kernel runtime archive. |
| `apple/<build>/<filename>` | Optional IPSW members extracted from the exact build in the Apple lock. The collection uses `26A434/kernelcache.release.vma2` and `26C5035r/kernelcache.release.mac17j`. For volumes, supply the three OS images (plain names from the lock) and the static, System and App trust caches from 26C5035r if Apple's URLs expire. |
| `ubuntu-pad2pro-v1.0.1-setup-boot.img` | Optional copy of the locked setup boot image of the OnePlus Ubuntu release. The RAM installer uses its Linux Image and device tree, and the macOS boot images use its device tree as the ABL device tree; both are checked against their SHA-256. |

For offline builds, place the remaining locked files directly under the input directory using their `filename` entries. Optional Git mirrors live under `git/` using the names `builder`, `xnu`, `bootstrap_cmds-linux`, `cctools-port-linux`, `refer-libdispatch`, `refer-libplatform`, `refer-AvailabilityVersions`, `ArmCpu`, `ArmDTPlatform`, `native` and `lzfse`. The optional `git/uefi/` cache is the UEFI source with the submodule checkouts in the paths in the firmware lock. The builder revision pins its Linux compiler adapters, cctools, MIG, platform libraries and generated IIG headers transitively in its own locks.

### Apple SDKs on Linux

Download Xcode 26.5 and Xcode 26.1 as `.xip` from Apple Developer Downloads (the links are in `pins/kernel-build.lock.toml`, sign-in required) and pass both to one command:

```sh
tools/apple-sdk --inputs /path/to/inputs Xcode_26.5_Apple_silicon.xip Xcode_26.1_Apple_silicon.xip
```

A `.xip` is a xar archive whose `Content` member is a pbzx stream of a cpio archive; the tool decompresses the stream in parallel and reads the odc cpio archive directly (resolving cross-directory hardlinks) to keep only the `iPhoneOS*.sdk` and `MacOSX*.sdk` directories, then installs an SDK only when the SHA-256 of its `SDKSettings.json` matches the lock. Other SDK versions are reported and discarded, SDKs already in place are skipped, and only the SDK directories are kept. The Xcode archives are not needed afterwards. A Command Line Tools `.pkg`, the same xar, pbzx and cpio layering, is read the same way; its macOS SDK is accepted only if it matches the lock too.

### Reproduce the bundled stock firmware

Normal builds do not need this. The command below recovers the bundled C.34 UEFI configuration and the four Adreno files from the tablet's Ubuntu into a separate inputs directory, for comparison or maintenance:

```sh
python3 tools/stock-inputs.py --ssh user@tablet --inputs /path/to/inputs
```

The tablet needs Python 3, `lsblk` and SSH access; the tablet's `zstd` decompresses compressed firmware. The SSH account needs read access to the active UEFI partition; the tool tries `sudo -n cat` if direct access is denied, and uses read-only `sudo -n blkid -p` if partition attributes require it. All output stays on the build host. The tool checks the active slot from the kernel command line, bootconfig and device tree; this device's bootloader sometimes omits the slot, and then the active and unbootable GPT attributes of the two boot partitions identify the unique active slot, from whose `uefi_a` or `uefi_b` it extracts `SecParti.cfg`. GPU firmware is read from `/usr/lib/firmware/qcom`, including the model-signed ZAP under `sm8750/erhai`; generic Linux firmware with the same name may differ from C.34. The tool lists any files still missing and keeps the inputs that passed verification.

`firmware/vendor/erhai/audio/` also holds the ODM AW88261 model profile. The build checks its SHA-256 and compiles it into the audio driver; the amplifiers' voltage and current calibration is read from each chip's own efuses at boot. [Members and provenance](../pins/audio.lock.toml)

### Reuse encrypted Apple images

Place each pinned `.dmg.aea` under `inputs/apple/<build>/`. If you already have its Apple FCS PEM, place it at `inputs/apple/<build>/keys/<full .aea filename>.fcs.pem`. The builder verifies the ciphertext and key digests and decrypts in the output directory; when a local key is absent, it retrieves the key from Apple. Alternatively, place decrypted images under their locked plaintext names in the same build directory. [Apple members and digests](../pins/apple.lock.toml)

## Kernel, firmware and boot image

```sh
tools/build boot --inputs /path/to/inputs --output /path/to/build
```

This builds the patched arm64e XNU, links ArmCpu and ArmDTPlatform, compiles the native drivers, links the mac17j kernel collection and compiles the board UEFI with DarwinBoot. The output is a temporary-boot Android v2 image at `boot.img`. With no Data seed, it is a diagnostic kernel boot. For individual components use the same command with the target `kernel`, `collection` or `firmware`. Their outputs are `builder/out/k27/kernel.macho`, `kernelcollection.bin` and `erhai.fd`.

To package an existing configured desktop, add `--data-seed /path/to/scratch-data.img --project-image /path/to/scratch-project.img --trust-cache /path/to/graphics.trustcache --root-image /path/to/root.img`. The seed, project image and trust cache must match the prepared system volumes. This boot profile uses volatile Data. The storage driver is compiled with UFS writes disabled. The `desktop` target builds these matching inputs automatically. The `boot` target also accepts `--persistent-data` with a seed and trust cache.

The desktop build finishes bundle metadata, signing and all file overlays before assembling the root image and Data seed. It then scans Mach-O files in those final images read-only and generates the trust cache using XNU's CodeDirectory selection order. The packager reads its actual output payload, checks that its Data matches the scanned seed, and checks each hash against the embedded trust cache. Missing entries list their paths and fail the build before replacing an existing artifact. `inventory.json` records the inventory; `non-user-executable.json` separately records GPU shaders and boot kernels without a userspace CodeDirectory, plus unselected unsigned x86 FAT slices whose signed ARM64 counterparts are checked. An unsigned ARM64 userspace program always fails. Direct invocations of `tools/boot-build-kc.py` with Data also require `--root-image` and `--trust-inventory` from the final scan. If programs on an initialized external Data volume are replaced, regenerate the trust cache from those replacement bytes.

## APFS volumes

The build host needs x86_64 QEMU with access to `/dev/kvm`, busybox-static, GNU tar, cpio, make, gcc-13, dpkg-deb, and the libelf runtime used by the kernel tools. The `desktop` and `volumes` targets fetch the guest kernel image, common headers and amd64 generic headers from a fixed Ubuntu snapshot, extract the three packages (about 31.5 MiB) into the output directory, and build the APFS module there. The host keeps its own kernel. For offline builds, place the three files named under `guest.debs` in `pins/image-tools.lock.toml` directly in `--inputs`. A disposable Linux guest reads and writes the local APFS images.

```sh
tools/build volumes --inputs /path/to/inputs --output /path/to/build
```

This writes `volumes/root.img` (OS and SystemOS), `volumes/data.img` (50 GiB sparse APFS by default), `volumes/scratch-data.img` (packed RAM seed), `volumes/scratch-project.img` (packed project image, built when the recipe has `volume = "Project"` files) and `volumes/apple.trustcache` (Apple modules). Set `--data-size-mib` to choose the Data capacity. Pass a private `--recipe /path/to/desktop.toml` to supply account settings and local file overlays. The APFS tools can use the pinned Git commits or the corresponding `apfsprogs-1bd1c1c2.tar.gz` and `linux-apfs-rw-03187127.tar.gz` archives in the input directory.

## Graphics userspace sources

```sh
tools/build graphics --inputs /path/to/inputs --output /path/to/build
```

`metal` applies the project patches to the pinned NativeMetal, metal2vulkan and builder sources. It compiles the single-plane IOSurface frontend, plugin entry point, error reporter and arm64e Rust bridge archive. The three objects are under `metal/`, and the archive is under `metal/builder/out/metal/bridge/target/arm64e-apple-darwin/release/`. Online builds use the dated official Rust nightly and Cargo.lock. Offline inputs can include `git/NativeMetal`, `git/metal2vulkan` and the standard `rustup/` and `cargo/` caches, including rust-src and the crate registry.

`turnip-source` takes the pinned upstream Mesa, applies the series in `userland/turnip/patches` in order (each file names its origin) and prepares the native driver ABI headers under `turnip/mesa` and `turnip/abi`. Supply an optional mirror as `git/mesa`. The `turnip` target builds the arm64e dylib using Apple ld-classic inside Darling. `graphics` also links the native Metal bundle, seals it with the pinned rcodesign, and builds the firmware loader and Metal probe. The resulting files are under `graphics/`. Optional local downloads for this stage are `debs_20260608.zip` and `apple-codesign-0.29.0-x86_64-unknown-linux-musl.tar.gz`. Darling uses a separate local Docker container with SYS_ADMIN and SYS_PTRACE for its runtime. The Linux cross-compiler communicates with ld-classic over a local link-request socket.

## Kernel source

```sh
python3 tools/xnu-tree sync /path/to/xnu
```

The kernel lock defines the Apple revision and the patch series every patch and its order. Use `--reference /path/to/xnu-git` to reuse an existing XNU checkout. Run `python3 tools/xnu-tree export /path/to/xnu` to export commits from the generated tree.

After appending implementation-only XNU patches, `tools/build kernel-update --inputs /path/to/inputs --output /path/to/build` fast-forwards the clean generated tree and rebuilds changed kernel objects. Re-run `boot` or `desktop` to relink its collection. Changes to the storage driver sources and shared storage headers trigger a rebuild of their objects. Use a fresh output when changing toolchain pins, kernel headers, graphics sources or the account/volume recipe.

## Wi-Fi on an existing Data volume (development debugging)

A fresh `desktop` build includes PianoWifi, PianoWifiEthernet, the WCN7860 firmware, the firmware loader, the supplicant, the desktop controls, the CoreWLAN join helper and launchd jobs; regular updates replace `BOOT.BIN` (the read-only project image) via `tools/install update`, see [Upgrade](INSTALL.en.md#upgrade). The standalone `wifi` target below is only for incremental developer debugging against an existing persistent Data volume, supplying its current trust cache:

```sh
tools/build wifi --persistent-data --inputs /path/to/inputs --output /path/to/build \
  --trust-cache /path/to/current.trustcache
```

This produces `kernelcollection-persistent.bin`, `wifi/install.tar` and `wifi/wifi.trustcache`. The merged trust cache retains the original modules and trusts all four new Mach-O executables. Use it with the matching kernel collection and existing Data seed. Default Wi‑Fi boot arguments live in [`tools/build`](../tools/build), with `piano-wifi-country=<country code>` derived from the desktop's system region (`CN` for Simplified Chinese). The controls and join helper look up the BSD interface published by PianoWifi80211.

With the matching kernel collection, `machdep.piano_wifi_phy` sets the PHY ceiling for the next association. Level 3 enables 5 GHz HE80 and level 4 enables contiguous HE160. Changing the level as root triggers reassociation. Inspect `piano-wifi-he-firmware` and the scan entry’s `he` with `ioreg -rc PianoWifi -l`, then read `sysctl -n machdep.piano_wifi_datapath`. Associated WMI modes 18 and 20 indicate HE80 and HE160. On channel 44, HE160 reports `center1=5210 center2=5250` for the primary 80 MHz and the full 160 MHz channel. Compare deltas in `no_buffer`, `ring_full`, `family_drops`, `completions` and `ready_repoll` across the same transfer.

If HE is skipped, read `piano-wifi-ext-diag` and `piano-wifi-ext2-diag` from the same IORegistry entry. They report the received payload lengths, top-level tag/length pairs and decoder results. The EXT diagnostic also identifies the capability mode, PHY bitmap and number of 5 GHz candidates. In `piano-wifi-he-firmware`, `range5` and `hal_range5` give the selected PHY’s raw MAC/PHY and HAL frequency bounds in MHz. The OSData properties `piano-wifi-ext-raw` and `piano-wifi-ext2-raw` contain the complete respective WMI payloads.

Install the tar on macOS as root with `/usr/bin/tar -xpf /path/to/install.tar -C /`. It adds 16 Wi-Fi files to Data. Launchd loads the jobs on the next boot with the matching kernel collection and trust cache. For a running system already using that pair, register the new jobs with:

```sh
for job in com.unixnu.piano-wifi-join com.unixnu.piano-wifi-supplicant \
           com.unixnu.piano-wifi-controls org.erhai.wcn7860-firmware \
           com.unixnu.piano-airportd-kick; do
  /bin/launchctl bootstrap system "/Library/LaunchDaemons/$job.plist"
done
```

For rollback, restore the previous boot payload and remove the Wi-Fi files listed by `tar -tf install.tar`. Back up any existing files at those paths before replacing them. Network credentials remain local to macOS. For an offline source build, provide the optional Git mirror at `inputs/git/wifi`. [Wi-Fi sources and tool pins](../pins/wifi.lock.toml)

## Transfer the install tar over USB NCM

The desktop boot argument `piano-usb-net=1` enables USB Ethernet. Connect the tablet to the Linux build host, add a temporary IPv6 link-local address to its NCM interface and serve the install tar on that interface.

```sh
ncm=$(ip -o link | awk '/link\/ether 02:50:49:41:4e:03 / {gsub(/:$/, "", $2); print $2; exit}')
test -n "$ncm" || exit 1
managed=$(LC_ALL=C nmcli -g GENERAL.NM-MANAGED device show "$ncm" 2>/dev/null) || managed=no
if [ "$managed" = yes ]; then sudo nmcli device set "$ncm" managed no || exit 1; fi
sudo ip link set "$ncm" up && sudo ip -6 addr add fe80::1/64 dev "$ncm" nodad || exit 1
python3 -m http.server 8765 --bind "fe80::1%$ncm" --directory /path/to/build/wifi
```

macOS configures its link-local address automatically. Find the NCM interface by its device MAC and download the file through that interface.

```sh
ncm=$(/sbin/ifconfig -a | awk '/^[^[:space:]]/ {n=$1; sub(/:$/, "", n)} /ether 02:50:49:41:4e:02/ {print n; exit}')
test -n "$ncm" || exit 1
/usr/bin/curl --noproxy '*' --interface "$ncm" -fS "http://[fe80::1%25${ncm}]:8765/install.tar" -o /private/tmp/wifi-install.tar
```

After the transfer, press Ctrl-C on the Linux host to stop the server. In the same terminal, remove the temporary address and restore the previous NetworkManager setting.

```sh
sudo ip -6 addr del fe80::1/64 dev "$ncm"
if [ "$managed" = yes ]; then sudo nmcli device set "$ncm" managed yes; fi
```

### Internal speaker and ADSP firmware

`ErhaiAdsp` loads the split ADSP and DTB images read-only from the tablet's own stock `modem_a` partition at boot through `NativeUfs` (falling back to `modem_b`), so the build packages no ADSP firmware. The amplifier profile is compiled into the audio driver; nothing else is installed. The WCD9390 microphones expose 48 kHz stereo input through the standard system audio interface, with board routing from `board.toml` and no additional firmware extraction. [Audio input manifest](../pins/audio.lock.toml); the microphone sources are listed in [NOTICE](../NOTICE)

## Bluetooth and suspend-to-idle (WCN7860 / `s2idle`)

Desktop builds include `PianoBluetooth` (loading WCN7860 firmware directly from the stock `bluetooth_a` partition and presenting an in-kernel POSIX H4 UART compatibility shim to stock unmodified `BlueTool` and `bluetoothd`, with no userspace overlay), `PianoPolicy` and `s2idle` system suspend (default boot arguments are in [`tools/build`](../tools/build)). Updating Bluetooth requires only relinking the kernel collection (`tools/build collection`) and refreshing the boot bundle; for the extra debug features enabled by `--development` (including `/usr/local/bin/erhai-bt-probe`), see [Security](../SECURITY.en.md). Build parallelism defaults to `ERHAI_BUILD_JOBS` or all host CPU cores.

## Native display (zero-copy DPU & PCC), hardware video decode, sensors, and USB host

Desktop builds enable four additional native subsystems by default, with the authoritative boot arguments defined in [`tools/build`](../tools/build) (when `boot-args` exceeds the 896-byte head cap, `tools/boot-build-kc.py` automatically spills the tail into ADT `/chosen/piano-boot-args`, merged by XNU's `PE_boot_args_extend()` up to 4096 bytes):

- **Native display (`PianoDpu` + `NativeGopDisplay`)**: Enables 4-pipe VIG zero-copy `'&BGA'` flips and DSPP color matrix (adapted to macOS 27.3's 120-byte `IOMFBColorFixedMatrix`), with physical panel dimensions (`274x193 mm`) in `boards/erhai/gop.toml`.
- **Hardware video decode (`PianoVideo` SM8750 Iris VPU 3.5 + VideoToolbox)**: By default reserves the decoder's 256 MiB DMA buffer at boot and publishes the hardware decoder to VideoToolbox (`kern.piano_video_vt` = `2`; pass `piano-video-vt=0` to stay on software decode and skip the 256 MiB reservation). The `vpu35_4v.mbn` firmware is bundled in the repository (`firmware/vendor/erhai/PianoVideo/vpu35_4v.mbn`, pinned in `pins/vendor-firmware.lock.toml`), verified at build time and staged into the project image at `/Library/Firmware/PianoVideo/vpu35_4v.mbn` for every boot path, with no manual extraction required.
- **Sensors, auto-brightness, and auto-rotation (`PianoSensors` + `PianoAuto`)**: Exposes the ambient-light sensor as a native `IOHIDEventService` to CoreBrightness for automatic brightness. The installer and `update` read this tablet's calibration, build the private `erhai-sensors.pack` and write it to `/EFI/DARWIN/erhai-sensors.pack` on `macos_esp`; to build it by hand, use `python3 drivers/soc/sensors/make-erhai-sensor-pack.py` (**never commit it to a public repository**). The `piano-rotated` LaunchAgent and `ErhaiTouchHID` 4-way touch rotation ship in the project image and upgrade via `tools/install update`; standalone `tools/build rotate` is only for developer debugging.
- **USB-C host role and Apple xHCI (`PianoUsbHost` + `PianoXhciHost`)**: Shares UCSI/port notifications via `ErhaiPower` to switch cleanly between USB device mode (NCM/HID) and Apple xHCI host mode (`PianoXhciHost`, an `AppleUSBXHCI` subclass).

## Backlight calibration

The paired Erhai KTZ8868 controllers use the bundled C.34 model luminance table and matching factory register map. The build generates their mapping and enables system brightness and display power control without extracting files from the user's device. Nits are factory calibration values across all 2048 levels; absolute luminance varies between panels. The sources are in the `.license` files under `drivers/board/erhai/backlight/vendor/` and in [NOTICE](../NOTICE).

## Keyboard cover

Desktop builds include the keyboard cover driver and its shared ADSP dependency. The cover retains its own MCU firmware; users do not need to extract or flash it. The keyboard cover shares the `ErhaiAdsp` runtime loader with the speakers; see [Internal speaker and ADSP firmware](#internal-speaker-and-adsp-firmware). The driver handles firmware service startup, cover attachment and control responses, publishing separate HID endpoints for the keyboard (including media keys and Caps state) and five-slot trackpad.

## Version identity

The root `VERSION` supplies the project version; builds read the revision from Git HEAD. XNU, the KC, the camera App and Data seed share this source. Users can inspect it with `ioreg`, `uname -v` and `/Library/Application Support/onepluspad-2pro-macos/VERSION`; see [how to check the version](FAQ.en.md#how-to-check-the-version).

Project bundle attribution comes from the required `copyright` field in each driver JSON descriptor. When link descriptors remain in pinned upstream sources, the local same-name JSON owns only bundle metadata. The camera uses the same field in `APP_CONFIG`. An explicit empty string denotes original project code; the build appends the project copyright. Missing or non-string fields fail the build.

## Standalone installer and bundle

The installation host needs only Python and fastboot. One command on the Linux build host produces the install bundle:

```sh
tools/build bundle --inputs /path/to/inputs --output /path/to/build \
  --layout linux-macos --serial DEVICE_SERIAL
```

`--layout` accepts four layouts: `macos` (single boot), `android-macos`, `linux-macos` and `android-linux-macos`. Before the first step the command checks the host programs and libraries, Docker and the privileges of the Apple linker container, `/dev/kvm`, the free space of the output and Docker filesystems, the memory map or `--serial`, and the Apple inputs with their SHA-256 values; it lists every problem at once and exits without building. It then builds the XNU kernel first, the step that uses the iPhoneOS SDK and the KDK, so that a wrong Apple input stops the build within minutes. The command then builds `stage0.bin` and the RAM installer with the released Linux kernel; then the desktop, always in the configuration an installation uses (`--esp --persistent-data --reset-after 0`); and finally packs `UniXNU.efi` (plus `Ext4Dxe.efi` for Linux layouts), `unixnu.toml`, `stage0.bin`, `boot-esp-persistent.img` and the system images into `bundle-<layout>/` in the output directory and prints the installation preview command. The Data capacity follows from the layout and the actual root length: the same build assembles the root first and then builds a Data seed of that capacity. A bundle carries no tablet's identity: the ECID in the device tree (XNU derives the hardware UUID from it, and the Bluetooth address follows from it) and the Wi‑Fi address are placeholders, and the installer generates both for each tablet at installation, see [Installation](INSTALL.en.md#installation); tablets with the same memory map can share one bundle, while a different memory map requires rebuilding, see [Target memory map](#target-memory-map).

When `--inputs` holds no memory map `erhai-memory.json`, `--serial` makes the command boot the tablet once into the RAM installer it has just built, before the desktop build starts, read the map without writing anything, and save it in `--inputs`; the tablet then returns to fastboot. Put the tablet in bootloader fastboot and connect USB before starting, with the host's serial rule installed as described in [preparation](INSTALL.en.md#preparation). With a memory map already in place, for example one read from Ubuntu as described [above](#target-memory-map), omit `--serial`; the command then does not touch the tablet.

In an output directory where `desktop` has already run, the kernel, drivers, firmware, graphics libraries and system volumes are reused once their own inputs check out; the Data seed is rebuilt only when its capacity does not match the layout, followed by a new BOOT.BIN. The RAM installer, boot images and bundle are regenerated each time, which takes a few minutes. Building both layouts in turn in one output directory rebuilds the Data seed and BOOT.BIN for the later one; the bundle built first carries its own BOOT.BIN and stays valid. `--dry-run` runs the checks, then only lists the commands it would run and whether the Data seed would be reused or rebuilt.

`--esp-files /path/to/esp-files` adds any extra shared ESP files at their relative ESP paths. Files in a bundle are the same on every tablet: the installer generates the sensor pack and the identity file for each tablet, so leave them out of here, or every tablet installed from the bundle would use one tablet's calibration. `--recipe` works as for `desktop`.

Default builds already include USB NCM networking and kernel logs; `--development` additionally enables the unauthenticated USB root shell, remote HID / touch / keyboard injection and stages `erhai-bt-probe`, for developers debugging a test device only. Leave it off on devices in daily use; see [Security](../SECURITY.en.md) for the exact boundaries.

Bundles can be large and contain Apple files and device inputs; keep them local. See [installation](INSTALL.en.md#installation). Offline regressions do not touch devices:

```sh
python3 tests/installer/test_install.py --logs /path/to/private-test-logs -v
python3 tests/installer/test_transport.py -v
```

The first command also accepts `--recorded-gpt /path/to/private-gpt-capture.txt` containing this tablet's `sgdisk --print`, `--info` and `lsblk` capture. Source fixtures retain only shared geometry; real device GUIDs remain in local logs.

### Step by step (developers)

`bundle` runs the following steps in order; run one by hand when changing or debugging it. These steps run on the Linux build host in fixed containers. The RAM installer uses the pinned released Linux Image and device tree without depending on installed Ubuntu; `boot/installer/socinfo.ko` is a module of the same release and changes with the kernel (see `pins/installer.lock.toml`). BusyBox, distribution `sgdisk` and runtime libraries are locked in `pins/installer.lock.toml`; downloads are checked without modifying host packages.

```sh
python3 tools/installer-build --inputs /path/to/inputs --output /path/to/ram-installer
```

Outputs include `installer.img`, `initramfs.cpio.gz`, `initramfs.list`, `root/init` and `build.json`. RAM userspace communicates over ACM serial, mounts no internal filesystem automatically and initially sets the disk read-only. It returns to fastboot with a normal reset once the host has sent no command for 900 seconds, or one command has run that long (adjust with `--session-seconds`); it also has Gunyah watchdog feeding and an explicit `RESTART2("bootloader")` return helper. Deep idle is disabled for this short maintenance boot so the hypervisor does not freeze the watchdog when all CPUs idle. Start with read-only inspection, optionally extracting this tablet's authorized memory map:

```sh
python3 tools/install inspect --serial DEVICE_SERIAL \
  --installer-image /path/to/ram-installer/installer.img \
  --memory-output /path/to/memory.json
```

Pass that JSON as `--memory-map` to the desktop build; installed Ubuntu is no longer needed to collect it. After preparing matching `root.img`, `BOOT.BIN`, `stage0.bin`, production `boot-esp-persistent.img` and the ESP firmware directory carrying `EFI/UniXNU/UniXNU.efi` (plus `Ext4Dxe.efi` for Linux layouts), the installer composes the final `boot_a` on the host with `tools/boot-hook.py` (`--android` preserves the stock Android v4 kernel on layouts with Android; `--no-android` builds a standalone Stage 0 image) and verifies a healthy default boot via `fastboot boot` before writing `boot_a`:

```sh
tools/build stage0 --inputs /path/to/inputs --output /path/to/build
```

The Data capacity must match the target layout and the actual root length. `tools/build desktop --layout linux-macos` (or `macos`, `android-macos`, `android-linux-macos`) takes this value after assembling the root and before building the Data seed, and rebuilds an existing seed of another capacity. When you set `--data-size-mib` yourself, query it first and reuse the value for packaging; recalculate when the root length or layout changes.

```sh
data_mib=$(python3 tools/installer-pack --print-data-size-mib --layout linux-macos \
  --root /path/to/build/desktop/volumes/root.img)
```

```sh
python3 tools/installer-pack --inputs /path/to/inputs \
  --installer-image /path/to/ram-installer/installer.img \
  --root /path/to/build/desktop/volumes/root.img --payload /path/to/build/BOOT.BIN \
  --stage0 /path/to/build/stage0.bin --uefi-esp /path/to/build/boot-esp-persistent.img \
  --esp-files /path/to/esp-files \
  --layout linux-macos --data-size-mib "$data_mib" --version <version> --output /path/to/bundle
```

For single-boot or Android-bearing layouts, pass the matching `--layout` to both the query and packaging. `--data-size-mib` must match the logical Data capacity used to generate BOOT.BIN. Pass `EFI/UniXNU/` and any other shared ESP files using `--esp-files /path/to/esp-files`, preserving relative ESP paths; the installer writes the sensor pack and the identity file for each tablet, so they stay out of the bundle. Packaging produces sparse root, a 1 GiB FAT ESP, BOOT.BIN, VERSION, `stage0.bin`, `uefi-esp.img`, `UniXNU.efi`, `unixnu.toml` (plus `Ext4Dxe.efi` for Linux layouts) and format-2 `install.json`. Installation patches FAT hidden-sector fields to the calculated ESP LBA and converts it to sparse. VERSION records the version, raw root content identity and Data length for update compatibility. Raw root zero regions use sparse FILL so old filesystem bytes cannot remain in blocks that should be zero.

Installer partition geometry constraints (for the four layout allocations, see [Installation](INSTALL.en.md#installation)): the RAM environment's distribution `sgdisk` edits GPT, preserving the first fourteen stock partitions and userdata's start, type, unique GUID and attributes; partitions after `userdata` use 8 MiB alignment, and with Linux present Linux and macOS split the remaining space equally within 8 MiB. `macos_root` is at least 48 GiB, so a later, larger system volume can be flashed in place without repartitioning and erasing Data; a longer full logical length of `root.img` is rounded up to alignment instead, never the sparse file's allocated disk space. `macos_esp` must have the EFI System type; `macos_root` and `macos_data` must have the Apple APFS type.

Overlay capacity: with `N=ceil(logical_Data_bytes/4096)`, `macos_data` needs at least `4096*(1+ceil(N/32768)+N)` bytes. On the 512 GB layout with a 48 GiB root, the four layouts give Data capacities of `404435 MiB` (`macos` and `android-macos`) and `177130 MiB` (`linux-macos` and `android-linux-macos`). Each layout needs its own full-capacity payload; existing file systems are not grown automatically. ESP, the complete root and the Data initialization block are written as Android sparse images with `fastboot -S 256M flash`. The Data seed is inside `BOOT.BIN`; **never flash APFS `data.img` or `scratch-data.img` to `macos_data`**: installation initializes only the overlay header, and the driver then expands the seed.
