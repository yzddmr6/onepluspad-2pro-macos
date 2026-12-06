<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Pinned inputs

[中文](README.md)

Git inputs are pinned by URL and commit; downloaded files by SHA-256. SDK settings hashes cover only SDKSettings.json, not the entire SDK. Apple inputs stay outside this repository.

- [apple.lock.toml](apple.lock.toml)
- [audio.lock.toml](audio.lock.toml)
- [bluetooth.lock.toml](bluetooth.lock.toml)
- [camera.lock.toml](camera.lock.toml)
- [firmware.lock.toml](firmware.lock.toml)
- [gpu.lock.toml](gpu.lock.toml)
- [image-tools.lock.toml](image-tools.lock.toml)
- [installer.lock.toml](installer.lock.toml)
- [kernel-build.lock.toml](kernel-build.lock.toml)
- [kernel.lock.toml](kernel.lock.toml)
- [keyboard.lock.toml](keyboard.lock.toml)
- [keystore.lock.toml](keystore.lock.toml)
- [perf-benchmarks.lock.toml](perf-benchmarks.lock.toml)
- [power.lock.toml](power.lock.toml)
- [sensors.lock.toml](sensors.lock.toml)
- [software-aes.lock.toml](software-aes.lock.toml)
- [stock-license-status.lock.toml](stock-license-status.lock.toml)
- [usb-host.lock.toml](usb-host.lock.toml)
- [vendor-firmware.lock.toml](vendor-firmware.lock.toml)
- [video.lock.toml](video.lock.toml)
- [wifi.lock.toml](wifi.lock.toml)

The builder pinned in kernel-build.lock.toml supplies its own locks for NativeMetal, metal2vulkan, Rust and build dependencies. Follow that fixed builder and its lockfiles; do not maintain a second copy of those pins.

stock-license-status.lock.toml lists every bundled stock member, including the panel brightness XML, with its redistribution status. Unknown permission is not a license grant.

When changing the Linux kernel pinned in `[linux_boot]` of kernel-build.lock.toml, replace `boot/installer/socinfo.ko` with the module from the same release's kernel package and update `[socinfo]` in installer.lock.toml.
