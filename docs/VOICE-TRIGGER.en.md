<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# "Hey Siri" voice trigger: architecture analysis and prototype design

[中文](VOICE-TRIGGER.md)

On Apple Silicon Macs, an Always-On Processor (AOP) runs first-pass wake-word spotting and hands pre-trigger audio to `corespeechd` in user space for second-pass confirmation and voice ID. This tablet has no Apple AOP, and Qualcomm's ADSP cannot execute Apple's `CorealisRTModel` directly.

This page documents the macOS 27.3.1 (`26C91`) voice-trigger chain, end-to-end prototype measurements on hardware, and the minimal architecture for [issue 547](https://github.com/yzddmr6/onepluspad-2pro-macos/issues/547). Only documentation and hardware prototype validation are complete; no implementation has been merged to the main branch yet.

## Results

End-to-end prototype measured on OPD2413 (macOS 27.3.1 / `26C91`, screen on), combining `/product/audio` ADT properties, a read-only `Sm8750AudioDevice` input tap, and `ErhaiAOPAudioPlugin.driver`:

| Metric | Measured result |
| --- | --- |
| Capability gates & tuning | `DeviceSupportsAlwaysListening = 1`, `DeviceSupportsSiriBargeIn = 1`, `AcousticID = 44`, `CSHasAOP() = YES`, `AVVCAggregateDevice` input channels = `4` |
| System Settings voice enrollment | Native "Listen for Hey Siri" control appears and completes enrollment with 0 errors |
| Live desktop wake-up | `corespeechd` pushes the 40,960-byte `zh-CN` `CorealisRTModel` and enables listening; saying "Hey Siri" fires first-pass trigger → `corespeechd` reads pre-trigger audio in `past-data mode`, passes second pass, opens Siri, and returns cleanly to `FirstPassRunningAOPOnly` |
| Resident CPU & memory | `ErhaiAOPAudioPlugin.driver`: **0.1%–0.3% steady-state CPU**, **6.85 MB RSS**; `corespeechd`: **0.0% idle CPU** |
| System power delta (5 interleaved runs, `SystemLoad`) | Idle median **6,044 mW** (4,436–7,264 mW); VA TX0 capture + 48→16 kHz decimation + NDE median **5,985 mW** (4,505–6,590 mW); delta median **−10 mW** (below screen-on noise floor) |
| Mic indicator & coexistence | `Sm8750AudioDevice Mic` reports `"is running" = No` while idle listening (no permanent orange indicator); concurrent 1 s CoreAudio `Mic` recording succeeds (95 IO callbacks) and restores `No` without interrupting voice trigger |
| Sandbox boundary | `Core-Audio-Driver-Service.helper` opens `Sm8750AudioUserClient` with `KERN_SUCCESS` and 0 IOKit sandbox denials; no system sandbox relaxations |

## System chain and root-cause boundaries

Live inspection of `libMobileGestalt.dylib`, `CoreSpeechFoundation.framework`, `CoreSpeech.framework`, `VoiceTrigger.framework`, and `AVFAudio.framework` on macOS 27.3.1 (`26C91`) shows that native "Hey Siri" depends on three layers:

### 1. DeviceTree `/product/audio` and capability gates

macOS does not infer AOP support from the model identifier (`Mac17,11`). Instead, `libMobileGestalt.dylib` reads `u32` properties from `IODeviceTree:/product/audio`:

| DeviceTree property | MobileGestalt key | Role |
| --- | --- | --- |
| `supports-always-listening` | `DeviceSupportsAlwaysListening` | Gates `CSHasAOP()`, `CSIsASMacWithAOP()`, `+[CSUtils isLocalVoiceTriggerAvailable]`, and `-[VTPreferences isVoiceTriggerAvailable]`; when absent, `corespeechd` skips allocating `CSBuiltInVoiceTrigger` and System Settings hides "Listen for Hey Siri" |
| `supports-barge-in` | `DeviceSupportsSiriBargeIn` | Gates Barge-In wake-word handling and self-trigger suppression during speaker playback |
| `acoustic-id` | `AcousticID` | Used by `AVFAudio`'s `GetModelPathComponent()` to select `/System/Library/Audio/Tunings/AID<N>/AVVC/` voice-recognition DSP graphs |

`boards/erhai/board.toml` previously had no `/product/audio` node, so every capability gate returned `NO` and `AcousticID` returned `0`. The preinstalled `com_apple_MobileAsset_VoiceTriggerAssetsASMac` asset is already present on the system volume and `corespeechd` compiles its `CacheIr` without error.

### 2. CoreAudio HAL AOP contract

Running continuous main-processor (AP) detection solely inside `corespeechd` is not possible on retail macOS 27.3.1:

- `+[CSBuiltInVoiceTriggerEnabledPolicy builtInVoiceTriggerEnabledPolicy]` no longer has `CSVoiceTriggerEnabledPolicyNonAOP` and returns `CSAlwaysDisabledPolicy` without an AOP.
- Even with `supports-always-listening` set, `-[CSFPreferences forceVoiceTriggerAPMode]` in `CSVoiceTriggerAPModeSuspendPolicyMac` is gated on `CSIsInternalBuild()`, which always returns `NO` on retail builds. It always falls through to `_addMacBargeInConditions`, unsuspending AP mode only while the built-in speaker is playing and relying solely on AOP while idle.

On a real Mac, `AVFAudio`'s `AVVoiceTriggerClient` does not open a kernel AOP UserClient directly. It looks up a hidden CoreAudio HAL input device with UID `AOP Audio-1` and exchanges 12 custom HAL properties:

- **Configuration and event dictionaries (`CFPropertyList` / `'plst'`)**: `'avtc'` carries the `CorealisRTModel` configuration dictionary; `'avto'` reports trigger event metadata (score, sample range, timestamps).
- **State and past-data scalars (raw 4-byte / `'raww'`)**: `'avte'` (enable listening), `'avta'` (available past-data frames), `'dspd'` / `'dapd'` / `'dmpd'` / `'dpel'` (past-data parameters), `'aoem'` / `'aoam'` / `'aosr'` / `'aolg'`.

`CSVoiceTriggerAlwaysOnProcessor` already validates `CorealisRTModel` with `CSKeywordAnalyzerNDEAPI` in `CoreSpeechFoundation.framework` before pushing it to `AOP Audio-1`; the same class exposes `checkForTriggerWithBytes:withNumberOfSamples:`, allowing Apple's exact first-pass model to execute on ARM64.

### 3. `AcousticID` and AVVC DSPGraph channel topology

During voice enrollment (`SSRVTUITrainingManager`) and second-pass recording, `AVVCAudioDeviceManager` builds a private `AVVCAggregateDevice` combining `AOP Audio-1` (input) and `Speaker` (2-channel playback reference), and `AVVCAudioQueueRecordingEngine` loads `aid<N>_mic_voice_recognition.{dspg,propstrip,austrip}` for the platform's `AcousticID`.

When `AcousticID` returns `0`, `GetModelPathComponent()` falls through (`Unexpected product 0xffffffff`) and attempts to open `/System/Library/Audio/Tunings/???/AVVC/???_mic_voice_recognition.propstrip`, failing with `OSStatus -10851`. Across all `AID3`–`AID50` tunings in macOS 27.3.1, only **`AID44`** (`InputDSP_2mic_2refs_16KHz`) uses **2 microphones + 2 speaker references (4 channels total)**, matching `Sm8750Audio`'s VA TX0 stereo microphone (`DEC0` + `DEC1`) and stereo speaker.

## Architecture

```mermaid
flowchart TB
    subgraph hw["Hardware & ADSP"]
        mic["VA TX0 stereo mic (48 kHz S16LE)"]
    end
    subgraph kernel["XNU Kernel (Sm8750Audio)"]
        dev["Sm8750AudioDevice (Mic)<br/>Separate halClients / tapClients refcounts<br/>ClientTypeInputTap = 1 (read-only shared ring)"]
    end
    subgraph host["com.apple.audio.Core-Audio-Driver-Service.xpc"]
        plugin["ErhaiAOPAudioPlugin.driver (AOP Audio-1)<br/>48→16 kHz stereo decimation + 6 s ring buffer<br/>CSKeywordAnalyzerNDEAPI (CorealisRTModel)"]
    end
    subgraph system["macOS Audio & Speech Frameworks"]
        hal["coreaudiod (HAL / 4ch AVVCAggregateDevice)"]
        cs["corespeechd (Second Pass / Barge-In / Siri)"]
        pref["SiriPreferenceExtension (Voice Enrollment)"]
    end
    mic --> dev
    dev -- "kIOMapReadOnly (audioDriverHost gated)" --> plugin
    dev -- "Standard IOAudio2Device (normal recording)" --> hal
    plugin -- "AudioServerPlugIn XPC (avtc / avte / avto + 2ch 16 kHz stream)" --> hal
    hal --> cs
    hal --> pref
```

| Module | Owns | Does not know | Estimated size |
| --- | --- | --- | ---: |
| DeviceTree `boards/erhai/board.toml` | `[adt.product.audio.u32]` (`supports-always-listening`, `supports-barge-in`, `acoustic-id = 44`) | Driver or HAL runtime state | 3 properties |
| Kernel `drivers/soc/audio/Sm8750Audio/` | Read-only input tap client (`ClientTypeInputTap = 1`) and split `halClients`/`tapClients` refcounting | Voice-trigger models or HAL properties | ~45 LOC |
| Userspace `userland/` (`ErhaiAOPAudioPlugin.driver`) | `AudioServerPlugIn` publishing 2ch 16 kHz `AOP Audio-1`, running `CSKeywordAnalyzerNDEAPI`, and serving pre-trigger ring audio | Second pass, voice enrollment, Siri UI | ~450 LOC |

## Key design decisions

### Read-only kernel tap: avoiding a permanent orange dot and TCC silence

Opening CoreAudio `Mic` from a background daemon hits non-interactive TCC zero-fill and keeps the system microphone-active state asserted (permanent orange menu-bar indicator).

`ClientTypeInputTap = 1` in `Sm8750AudioDevice` enforces three invariants:

- **Unchanged privilege gate**: reuses the existing `audioDriverHost(owningTask).allowed()` check so only `coreaudiod` and its driver host can connect.
- **Read-only mappings**: `EngineStatus` (extended at `+0x28`/`+0x30` with monotonic `inputWriteFrame`/`inputWriteHost`) and the 48 kHz ring buffer are mapped `kIOMapReadOnly`; control writes and format changes are rejected.
- **Split refcounts**: underlying PCM capture runs while `halClients + tapClients > 0`, whereas the IORegistry `"is running"` property tracks `halClients > 0` only. Idle listening shows no orange indicator, and ordinary `Mic` recording can start and stop concurrently without interrupting voice trigger.

### Out-of-process `AudioServerPlugIn` XPC marshaling and synchronization

Apple's built-in `AppleAOPAudioPlugin.driver` runs in-process inside `coreaudiod`, whereas third-party `AudioServerPlugIn` bundles run out-of-process inside Apple's platform binary `com.apple.audio.Core-Audio-Driver-Service.xpc`. Hardware testing verified four strict requirements:

1. **Custom property types**: 4-byte scalar selectors in `kAudioObjectPropertyCustomPropertyInfoList` must be declared `'raww'`, keeping `kAudioServerPlugInCustomPropertyDataTypeCFPropertyList` (`'plst'`) only for `'avtc'` and `'avto'`. Declaring scalars as `'plst'` crashes `coreaudiod`'s `AMCP::HAL::pack_property_data` with `SIGBUS` in `CFGetTypeID`.
2. **Plug-in and device exposure**: `kAudioObjectPropertyCustomPropertyInfoList` must be served on both `kAudioObjectPlugInObject` and the device object, or `coreaudiod` rejects custom property calls with `kAudioHardwareUnknownPropertyError`.
3. **`'avtc'` round-trip contract**: `AVVoiceTriggerClient::updateVoiceTriggerConfiguration:` registers an `'avtc'` listener and waits on a semaphore before returning, so the plug-in must emit an asynchronous `'avtc'` property-changed notification after loading the model. `enableVoiceTriggerListening:` reads `'avtc'` back as an `NSDictionary`, so `GetPropertyData('avtc')` must return the original dictionary rather than only the extracted raw model blob.
4. **IOKit sandbox & install location**: declaring `AudioServerPlugIn_IOKitUserClients = ["IOAudio2DeviceUserClient", "Sm8750AudioUserClient"]` in `Info.plist` permits the host process to open `Sm8750AudioUserClient` cleanly; installing the production bundle in `/System/Library/Audio/Plug-Ins/HAL/` in the OS image also eliminates `corespeechd`'s read-probe denial log against `/Library/Audio/Plug-Ins/HAL/`.

### `AID44` channel alignment and pre-trigger playback

`AOP Audio-1` exposes a 2-channel 16 kHz `Float32` input stream (3:1 decimated from VA TX0 stereo `DEC0` + `DEC1` into a 6-second ring buffer), forming a 4-channel `AVVCAggregateDevice` with the 2-channel `Speaker` tap to match `AID44` (`InputDSP_2mic_2refs_16KHz`). When first-pass detection emits `'avto'`, `StartIO` anchors playback at the pre-trigger frame (`gIORingAnchor`) and latches the first aggregate clock sample (`gIOFirstSample`) so `corespeechd` streams the buffered utterance continuously for second-pass confirmation.

## Alternatives considered

| Approach | Mechanism | Assessment |
| --- | --- | --- |
| A. Vocal Shortcuts | macOS [Vocal Shortcuts](https://support.apple.com/guide/mac-help/mchlf4548bb6/mac) running a shortcut to open Siri | Workaround outside the native pipeline; fine for personal use, not for merging |
| B. Standalone `corespeechd` AP mode | Keep main-processor detection running continuously without an AOP | Ruled out on retail macOS 27.3.1: `NonAOP` policy is removed and `forceVoiceTriggerAPMode` requires `CSIsInternalBuild()` |
| C. External wake-word daemon | Open-source detector (e.g. [sherpa-onnx](https://k2-fsa.github.io/sherpa/onnx/kws/index.html)) invoking Siri | Bypasses native voice ID, second pass, and Barge-In; adds an extra resident daemon and model stack |
| D1. Userspace `AOP Audio-1` HAL plug-in + kernel read-only tap | `/product/audio` (`acoustic-id = 44`), read-only `Sm8750AudioDevice` tap, and `ErhaiAOPAudioPlugin.driver` | Reuses native Settings, enrollment, second pass, and Barge-In end-to-end; 0.1%–0.3% steady-state CPU, negligible power delta, no sandbox relaxation, ~500 LOC total |
| D2. Kernel `AppleAOPAudioController` emulation | Match Apple's built-in `AppleAOPAudioPlugin.driver` over ADSP or main processor | Requires reverse-engineering and maintaining private kernel UserClient ABIs, and Qualcomm's ADSP cannot execute Apple's `CorealisRTModel` |

## Boundaries and next steps

- **Screen-off / sleep wake is out of scope**: the project currently runs with `sleep-disabled = 1` (no low-power suspend path), and Qualcomm's ADSP cannot execute `CorealisRTModel`, so ADSP offload is not pursued at this stage.
- **Linear PR split plan** (tracked in design RFC [issue 671](https://github.com/yzddmr6/onepluspad-2pro-macos/issues/671) per [CONTRIBUTING.en.md](../CONTRIBUTING.en.md)):
  1. `boards/erhai/board.toml`: add `[adt.product.audio.u32]` (`supports-always-listening`, `supports-barge-in`, `acoustic-id = 44`).
  2. `drivers/soc/audio/Sm8750Audio/`: add read-only input tap (`ClientTypeInputTap = 1`) with host ASan/UBSan unit tests.
  3. `userland/`: add `ErhaiAOPAudioPlugin.driver` and OS image integration.
