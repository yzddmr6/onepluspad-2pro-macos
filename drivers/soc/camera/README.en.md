<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](README.md)

# SmartSens camera components

`SmartSens.h` provides power sequencing, chip identification, full-size and binned register sequences, exposure/gain and shutdown for SC1300CS and SC820CS. The hardware adapter supplies device-tree parameters through `BoardSensor` and implements bus, reset, MCLK and rail votes through `Ops`. The caller must serialize the entire session across both sensors, not just individual register accesses.

`phyRear`, `phyFront` and `phyPll` are shared PHY supplies; the module never forwards their disable votes to hardware. Sensor supplies are enabled DOVDD → DVDD → AVDD and withdrawn in reverse. `Ops::vote` must withdraw only this driver's vote.

`ErhaiCameraIsp.h` builds on the shared `CameraIsp.h` primitives to provide a single real-time RAW10 software ISP (180-degree rotation, gain-adaptive demosaic, AWB, CCM, tone curve and 420v denoising) for the camera app, CLI and CoreMediaIO extension. Sensor configuration retains the native readout (BGGR, no mirror or flip). The output ABI must report BGGR and black level 64, avoiding a second rotation.

`Sm8750Camera.cpp` integrates these components with CAMSS, CCI/software I²C, SPMI, SMMU and the UserClient. `board-header.py` generates board parameters from the supplied TOML. See [integration instructions](INTEGRATION.en.md) for the complete build and system-volume wiring.

`camera_host.cpp` covers L1–L4, full readout, failure shutdown, shared-rail retention, SMMU write locking and UserClient frame leases. `camera_sensor_host.cpp` separately validates sensor tables, gain encoding, Bayer phase and rotation.

```sh
make -j4 test OUT=/path/to/output PACKAGE=/path/to/pinned/package BOARD=/path/to/board.toml
```

`CameraIsp.h` and `Sm8750CameraABI.h` originate from UniXNU under BSD-2-Clause-Patent; see `LICENSE` for the copyright notice. SmartSens register data and control encoding retain GPL-2.0-only and the Linux sources' original attribution; these files must not be relabeled BSD.
