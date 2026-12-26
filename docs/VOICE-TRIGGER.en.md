<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Native "Hey Siri" voice trigger

[中文](VOICE-TRIGGER.md)

The OnePlus Pad 2 Pro has no Apple Always-On Processor (AOP), and Qualcomm's ADSP cannot execute Apple's `CorealisRTModel` directly. This repository fills the minimal contract across DeviceTree, the kernel audio driver, and a userspace CoreAudio HAL plug-in to reuse native macOS "Hey Siri" settings, voice enrollment, second-pass confirmation, and Barge-In.

## How it works

- **Three layers**: `boards/erhai/board.toml` declares `supports-always-listening`, `supports-barge-in`, and `acoustic-id = 44` under `[adt.product.audio.u32]` (selecting `AID44`, 2 mics + 2 speaker references for a 4-channel aggregate); `drivers/soc/audio/Sm8750Audio/` adds a read-only input tap (`SM8750_AUDIO_CLIENT_TYPE_INPUT_TAP = 1`, `kIOMapReadOnly`) behind the existing `audioDriverHost` gate with separate HAL / tap refcounts so idle listening keeps the orange mic indicator off and coexists with normal `Mic` recording; `userland/aop-audio-plugin/` builds `ErhaiAOPAudioPlugin.driver` (installed at `/Library/Audio/Plug-Ins/HAL/ErhaiAOPAudioPlugin.driver`, gated by `DRIVER_UTILITIES['ErhaiAudio']`, hosted out-of-process by `com.apple.audio.Core-Audio-Driver-Service.xpc`), publishing hidden device `AOP Audio-1`, decimating 48 kHz stereo input to 16 kHz into a 6-second (375 KiB / 384,000 B) ring buffer, running `CorealisRTModel` via `CoreSpeechFoundation`'s `CSKeywordAnalyzerNDEAPI`, and delivering pre-trigger audio over standard CoreAudio HAL to `corespeechd` for second-pass confirmation and voice ID.
- **Off by default, capture on demand**: listening starts disabled and no tap is opened at boot; capture starts only when the user enables "Listen for Hey Siri" in System Settings → Apple Intelligence & Siri or initiates voice enrollment that opens HAL IO.
- **Release on disable, no disk writes or egress**: disabling the setting stops the tap thread, zeroes the 375 KiB ring buffer in memory, and closes the tap; when no ordinary recording client is active (`clientRefs.hal == 0`), the kernel powers the `ErhaiAudio` capture path down to `idle`. The plug-in runs inside Apple's sandbox with no file I/O or networking; audio stays in memory and leaves only over standard HAL to `coreaudiod` → `corespeechd` on a trigger or enrollment.
- **Maintainer invariants and fallback**: `kAudioObjectPropertyCustomPropertyInfoList` must be exposed on both plug-in and device objects, with 4-byte scalars declared `'raww'` and only `'avtc'` / `'avto'` declared `'plst'`; writing `'avtc'` must emit an async change notification and reading `'avtc'` must return the original dictionary; `Info.plist` declares `IOAudio2DeviceUserClient` and `Sm8750AudioUserClient` via `AudioServerPlugIn_IOKitUserClients` (no sandbox relaxations). `CSKeywordAnalyzerNDEAPI` and all required selectors are verified at runtime; if a future minor macOS update changes them, the plug-in falls back cleanly to "no Hey Siri" without affecting ordinary recording or playback.

## Power

Measured on OPD2413 (macOS 27.3.1 / `26C91`) on battery with the cover open, screen off, and the tablet awake (1 hour on vs 1 hour off): against a ~**1,840–1,850 mW** screen-off idle baseline, listening adds **30–54 mW** steady-state (`ErhaiAOPAudioPlugin.driver` **0.27%** CPU, `corespeechd` **0.07%**); when switched off, `ErhaiAudio` stays `idle` and plug-in CPU is **0.00%**.

## Sleep and wake

- **No listening during sleep**: the core power domain powers down during `s2idle` deep sleep and Qualcomm's ADSP cannot execute `CorealisRTModel`, so sleep wake-up is unsupported; closing the cover causes `corespeechd` to disable listening and release the tap, restricting listening to awake states (screen on and screen off while awake).
- **Wake recovery**: across 10 consecutive lid-close `s2idle` sleep/wake cycles on hardware with listening enabled (6.2–17.1 s each, lid wake), 10/10 cycles kept the plug-in process alive without crashes, automatically resumed `ErhaiAudio` streaming, re-triggered Siri, and completed a 1 s ordinary `Mic` recording cleanly with `"is running"` returning to `No`.
