# Sm8750Sensors

Piano's sensors for native macOS 27: ambient light (automatic brightness through ErhaiBacklight), the accelerometer (display rotation,
the normal landscape while the keyboard cover is attached), gyroscope, proximity and magnetometer reachable but unused. Every sensor
hangs off the audio DSP's sensor hub (the SSC in `msm/adsp/sensor_pd`), so this is three things on Sm8750Power's running DSP:

- the FastRPC reverse file service the sensor PD needs before it has any sensor (on Ubuntu hexagonrpcd, on Android sensors.qti):
  `fastrpcglink-apps-dsp`, attach to the sensors PD, `adsp_default_listener`, then `adsp_listener_next2` serving read-only `apps_std`
  calls from a pack of this tablet's own registry and configuration (`SensorsRpc.c`, `SensorsPack.c`, `../make-erhai-sensor-pack.py`);
- a QMI client of the hub's sensor client service 400 over Sm8750Power's router: SUID lookups, attributes, streams (`SensorsSsc.c`,
  `SensorsPb.c`);
- the policies: a safety governor that keeps the shared DSP (and its charger firmware) out of harm's way (`SensorsGuard.c`), the light
  curve and the rotation (`SensorsPolicy.c`), the streams' off/on lifecycle (Sm8750Rotate's `AutoStream.c`, `SensorsStream.c`).

A non-zero `sm8750-sensors` starts the driver; without it the driver declines in probe(). It reads the pack from the ESP, serves it to the
sensor PD (its arena backed by XNU pages through a stage-1 SMMU window), lists the sensors and streams the ambient light on
change and the accelerometer at 10 Hz, each on a QMI client of its own and only while a consumer needs it, published as
`sm8750-sensors-lux`, `-light`, `-edge`, `-seq`. The accelerometer's axes and the light sensor come from the board file
(`../board-header.py`).

| File | What |
|---|---|
| `SensorsPb.c/.h` | protobuf wire format (PaganiSensors, unchanged) |
| `SensorsSsc.c/.h` | QMI frames and the SNS messages of service 400 (PaganiSensors, unchanged) |
| `SensorsRpc.c/.h` | the FastRPC reverse file service, portable over an ops table (PaganiSensors; derived: the guard's admit hook) |
| `SensorsPack.c/.h` | the read-only file pack `../make-erhai-sensor-pack.py` builds |
| `SensorsFixed.c/.h`, `SensorsOrient.c/.h` | integer float conversions, axis maps, the orientation state machine (PaganiSensors, unchanged) |
| `Sm8750Sensors.cpp` | the kext: two threads, Sm8750Power's contract (channel, QRTR port, health, quiet), the pack, the arena, the SMMU streams, the properties |
| `SensorsGuard.c/.h`, `SensorsHealth.h` | new: when the client may act at all (DSP and charger first, tokens, backoff); Sm8750Power's report as its input |
| `SensorsClient.c/.h` | new: the SNS client on one QRTR port (SUID lookups, attributes) |
| `SensorsStream.c/.h` | new: the streams, each on its own QRTR port: the requests (514 / 513 / 10), the reports (1025, 768, 130), Sm8750Rotate's AutoStream rules, the outputs, the sleep teardown, a rate-limited log |
| `SensorsColour.h` | new: the XYZ of light known by its lux and colour temperature, for the HID event True Tone reads |
| `SensorsLoad.c/.h`, `FatVolume.c/.h` | new: the pack read whole from the ESP and checked; Sm8750Power's FAT reader (copy) |
| `Sm8750DspDomain.h` | shared stage-1 bank planner for all four sensor stream IDs |
| `SensorsPolicy.c/.h` | new: piano's facts, the light curve with smoothing and hysteresis, panel edge and rotation with the cover lock |
| `tests/` | `run-host-tests.py`: PaganiSensors' wire/fixed/orient/rpc tests, `bringup.c` (the file service's first messages), `erhai_board.c` (guard, policy, cross-checks against libqmi, libssc, Linux fastrpc.c and qualcomm/fastrpc), `streams.c` (the streams against a simulated hub sending the service's message shapes), `load.c` (the pack on the ESP) |

Tests: `python3 drivers/soc/sensors/Sm8750Sensors/tests/run-host-tests.py` (ASan/UBSan, synthetic inputs only; the loader test needs mtools). The pack holds a unit's calibration:
build it only from the owner's own tablet, outside the checkout; it is never committed. Sources and licences: `UPSTREAM`, `LICENSE`
(BSD-2-Clause-Patent).
