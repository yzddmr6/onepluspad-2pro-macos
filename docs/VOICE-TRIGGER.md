<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 原生“嘿 Siri”语音唤醒

[English](VOICE-TRIGGER.en.md)

一加平板 2 Pro 没有 Apple 常开协处理器（AOP），高通 ADSP 也无法直接运行 Apple 的 `CorealisRTModel`。本仓在设备树、内核音频驱动与用户态 CoreAudio HAL 插件三层补齐最小契约，复用 macOS 原生“嘿 Siri”设置、声纹训练、第二段确认与 Barge-In。

## 工作方式

- **三层分工**：`boards/erhai/board.toml` 在 `[adt.product.audio.u32]` 声明 `supports-always-listening`、`supports-barge-in` 与 `acoustic-id = 44`（对应 `AID44` 2 麦 + 2 扬声器参考 4 声道拓扑）；`drivers/soc/audio/Sm8750Audio/` 提供受既有 `audioDriverHost` 门控的只读输入分流（`SM8750_AUDIO_CLIENT_TYPE_INPUT_TAP = 1`、`kIOMapReadOnly`），并以独立的 HAL / tap 引用计数避免常亮橘色麦克风指示灯且保持普通 `Mic` 录音共存；`userland/aop-audio-plugin/` 的 `ErhaiAOPAudioPlugin.driver`（安装于 `/Library/Audio/Plug-Ins/HAL/ErhaiAOPAudioPlugin.driver`，受 `DRIVER_UTILITIES['ErhaiAudio']` 按需启用，由 `com.apple.audio.Core-Audio-Driver-Service.xpc` 进程外托管）发布隐藏设备 `AOP Audio-1`，将 48 kHz 双声道输入降采样至 16 kHz 写入 6 秒（375 KiB / 384,000 B）内存环形缓冲，调用 `CoreSpeechFoundation` 的 `CSKeywordAnalyzerNDEAPI` 运行 `CorealisRTModel`，命中后经标准 CoreAudio HAL 将触发前音频交由 `corespeechd` 完成第二段确认与声纹校验。
- **默认关闭、按需采集**：开机默认关闭监听，不打开分流；仅用户在「系统设置 → Apple 智能与 Siri」开启“聆听‘嘿 Siri’”或主动进行声纹训练打开 HAL IO 时才采集。
- **关闭后释放、不落盘不外传**：关闭开关后插件立即停止采集线程、清零 375 KiB 内存缓冲并断开分流；无普通录音客户端（`clientRefs.hal == 0`）时内核将 `ErhaiAudio` 采集链路断电回到 `idle`。插件运行于系统沙盒，无文件写入或网络通信，音频仅驻留内存并在触发或声纹训练时经标准 HAL 交给 `coreaudiod` → `corespeechd`。
- **维护者契约与安全降级**：`kAudioObjectPropertyCustomPropertyInfoList` 须同时暴露于插件与设备对象，4 字节标量声明 `'raww'`、仅 `'avtc'` / `'avto'` 声明 `'plst'`；`'avtc'` 写入后异步回发变更通知且读取原样返回配置字典；`Info.plist` 经 `AudioServerPlugIn_IOKitUserClients` 声明 `IOAudio2DeviceUserClient` 与 `Sm8750AudioUserClient`（无沙盒放宽）。运行时校验 `CSKeywordAnalyzerNDEAPI` 类与全部所需 selector，若未来 macOS 小版本变更接口，插件安全退回“无嘿 Siri”，不影响普通录音与播放。

## 功耗

在 OPD2413（macOS 27.3.1 / `26C91`）拔电、开盖、熄屏不睡眠状态下对比打开与关闭各 1 小时：在约 **1,840–1,850 mW** 熄屏空闲基线下，监听打开时稳态功耗增加 **30–54 mW**（`ErhaiAOPAudioPlugin.driver` 平均 CPU **0.27%**，`corespeechd` **0.07%**）；关闭后 `ErhaiAudio` 全程处于 `idle`，插件 CPU **0.00%**。

## 睡眠与唤醒

- **睡眠时不监听**：系统进入 `s2idle` 深度睡眠时核心电源域断电，且高通 ADSP 无法运行 `CorealisRTModel`，不支持睡眠期间语音唤醒；合盖时 `corespeechd` 会关闭监听并释放分流，仅在系统唤醒态（亮屏与熄屏不睡眠）监听。
- **唤醒恢复**：实机开启监听状态下连续合盖进出 `s2idle` 睡眠 10 次（每次 6.2–17.1 s，开盖唤醒），10/10 轮插件进程无崩溃、`ErhaiAudio` 自动恢复监听、10/10 轮重新唤起 Siri，且每轮 1 秒普通 `Mic` 录音正常并恢复 `"is running" = No`。
