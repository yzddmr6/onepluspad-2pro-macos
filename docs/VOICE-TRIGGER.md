<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# “嘿 Siri”语音唤醒：架构分析与原型设计

[English](VOICE-TRIGGER.en.md)

在 Apple Silicon Mac 上，“嘿 Siri”由常开协处理器（AOP）运行第一段唤醒检测，命中后再交由用户态 `corespeechd` 读取触发前历史音频完成第二段确认与声纹校验。本平板没有 Apple AOP，原厂高通 ADSP 也无法直接运行 Apple 的 `CorealisRTModel`。

本页记录 [issue 547](https://github.com/yzddmr6/onepluspad-2pro-macos/issues/547) 在 macOS 27.3.1（`26C91`）上的系统链路分析、实机端到端原型实测结果，以及最小架构方案。目前仅完成文档与实机原型验证，尚未向主分支合入实现代码。

## 实测结果

在 OPD2413 实机（macOS 27.3.1 / `26C91`，桌面常亮）上运行端到端原型（设备树 `/product/audio` + `Sm8750AudioDevice` 只读输入分流 + `ErhaiAOPAudioPlugin.driver`）：

| 指标 | 实测结果 |
| --- | --- |
| 能力门控与调音匹配 | `DeviceSupportsAlwaysListening = 1`、`DeviceSupportsSiriBargeIn = 1`、`AcousticID = 44`、`CSHasAOP() = YES`、`AVVCAggregateDevice` 输入通道数 = `4` |
| 系统设置声纹训练 | 原生“聆听‘嘿 Siri’”开关显示正常，全程 0 报错完成声纹注册 |
| 桌面端到端唤醒 | `corespeechd` 下发 40,960 B `zh-CN` `CorealisRTModel` 并开启监听；说出“嘿 Siri”后触发第一段命中、`corespeechd` 以 `past-data mode` 读取触发前缓冲通过第二段确认并唤起 Siri；结束后自动退回 `FirstPassRunningAOPOnly` |
| 常驻监听资源开销 | `ErhaiAOPAudioPlugin.driver` 稳态 CPU **0.1%–0.3%**、RSS **6.85 MB**；`corespeechd` 空闲 CPU **0.0%** |
| 整机功耗增量（5 轮交替采样，`SystemLoad`） | 空闲中位数 **6,044 mW**（4,436–7,264 mW）；VA TX0 采集 + 48→16 kHz 降采样 + NDE 检测中位数 **5,985 mW**（4,505–6,590 mW）；差值中位数 **−10 mW**（低于亮屏噪声底） |
| 麦克风指示灯与录音共存 | 空闲监听时 `Sm8750AudioDevice Mic` 的 `"is running" = No`（不常亮橘色指示灯）；并发开启普通 `Mic` 录音 1 秒（95 次 IO 回调正常）后停止，`Mic` 恢复 `No`，唤醒监听无中断 |
| 沙盒边界 | `Core-Audio-Driver-Service.helper` 打开 `Sm8750AudioUserClient` 返回 `KERN_SUCCESS`，0 条 IOKit 沙盒拒绝，无需放宽任何系统沙盒策略 |

## 系统链路与根因边界

在实机上对照 `libMobileGestalt.dylib`、`CoreSpeechFoundation.framework`、`CoreSpeech.framework`、`VoiceTrigger.framework` 与 `AVFAudio.framework` 核实，macOS 27.3.1 的原生“嘿 Siri”完整依赖三层契约，缺一不可：

### 1. 设备树 `/product/audio` 与能力门控

macOS 并不按机型标识（`Mac17,11`）假定存在 AOP，而是由 `libMobileGestalt.dylib` 直接读取 `IODeviceTree:/product/audio` 下的 `u32` 属性：

| 设备树属性 | MobileGestalt 键 | 作用 |
| --- | --- | --- |
| `supports-always-listening` | `DeviceSupportsAlwaysListening` | 控制 `CSHasAOP()`、`CSIsASMacWithAOP()`、`+[CSUtils isLocalVoiceTriggerAvailable]` 与 `-[VTPreferences isVoiceTriggerAvailable]`；缺失时 `corespeechd` 跳过分配 `CSBuiltInVoiceTrigger`，系统设置隐藏“聆听‘嘿 Siri’” |
| `supports-barge-in` | `DeviceSupportsSiriBargeIn` | 控制扬声器播放期间的打断唤醒（Barge-In）与自触发抑制策略 |
| `acoustic-id` | `AcousticID` | 供 `AVFAudio` 的 `GetModelPathComponent()` 选择 `/System/Library/Audio/Tunings/AID<N>/AVVC/` 下的语音识别 DSP 图 |

项目原先在 `boards/erhai/board.toml` 中没有 `/product/audio` 节点，因此所有能力门控均返回 `NO`，`AcousticID` 返回 `0`。预装语音模型资产 `com_apple_MobileAsset_VoiceTriggerAssetsASMac` 已随系统卷存在，且 `corespeechd` 可正常编译其 `CacheIr`。

### 2. CoreAudio HAL 层 AOP 接口协议

在零售版 macOS 27.3.1 上，无法仅靠 `corespeechd` 在主处理器上常开检测：

- `+[CSBuiltInVoiceTriggerEnabledPolicy builtInVoiceTriggerEnabledPolicy]` 已移除 `CSVoiceTriggerEnabledPolicyNonAOP`，无 AOP 时固定返回 `CSAlwaysDisabledPolicy`。
- 即使置位 `supports-always-listening`，`CSVoiceTriggerAPModeSuspendPolicyMac` 中允许常开主处理器检测的 `-[CSFPreferences forceVoiceTriggerAPMode]` 受 `CSIsInternalBuild()` 门控，零售版恒为 `NO`，固定走 `_addMacBargeInConditions`——仅在内置扬声器播放期间解除 AP 挂起，空闲时只依赖 AOP 第一段唤醒。

真 Mac 上，`AVFAudio` 的 `AVVoiceTriggerClient` 不直接打开内核 AOP UserClient，而是通过 CoreAudio HAL 查找 UID 为 `AOP Audio-1` 的隐藏输入设备，并经由 12 项自定义 HAL 属性交互：

- **配置与事件字典（`CFPropertyList` / `'plst'`）**：`'avtc'` 承载 `CorealisRTModel` 配置字典；`'avto'` 上报触发事件字典（得分、起止帧与时间戳）。
- **状态与历史缓冲标量（原始 4 字节 / `'raww'`）**：`'avte'`（监听开关）、`'avta'`（触发前可用历史帧数）、`'dspd'` / `'dapd'` / `'dmpd'` / `'dpel'`（历史数据缓冲参数）、`'aoem'` / `'aoam'` / `'aosr'` / `'aolg'`。

`CSVoiceTriggerAlwaysOnProcessor` 在下发 `CorealisRTModel` 之前本身就调用 `CoreSpeechFoundation.framework` 中的 `CSKeywordAnalyzerNDEAPI` 校验模型；该类直接提供 `checkForTriggerWithBytes:withNumberOfSamples:`，可在 ARM64 主处理器上执行同一份 Apple 第一段唤醒模型。

### 3. `AcousticID` 与 AVVC 语音识别 DSP 图

系统设置声纹训练（`SSRVTUITrainingManager`）与 `corespeechd` 第二段确认启动 `AVVoiceController` 录音时，`AVVCAudioDeviceManager` 会将 `AOP Audio-1`（输入）与 `Speaker`（2 声道播放回授）组合为私有聚合设备 `AVVCAggregateDevice`，再由 `AVVCAudioQueueRecordingEngine` 加载对应 `AID<N>` 的 `aid<N>_mic_voice_recognition.{dspg,propstrip,austrip}`。

当 `AcousticID` 为 `0` 时，`GetModelPathComponent()` 回退失败（`Unexpected product 0xffffffff`），拼出不存在的路径 `/System/Library/Audio/Tunings/???/AVVC/???_mic_voice_recognition.propstrip`，以 `OSStatus -10851` 中止录音。在 macOS 27.3.1 内置的全部 `AID3`–`AID50` 调音中，只有 **`AID44`**（`InputDSP_2mic_2refs_16KHz`）采用 **2 麦克风 + 2 扬声器参考（4 声道）** 拓扑，与本机 `Sm8750Audio` 的 VA TX0 双声道麦克风（`DEC0` + `DEC1`）和双声道扬声器完全一致。

## 结构

```mermaid
flowchart TB
    subgraph hw["硬件与 ADSP"]
        mic["VA TX0 双声道麦克风（48 kHz S16LE）"]
    end
    subgraph kernel["XNU 内核（Sm8750Audio）"]
        dev["Sm8750AudioDevice (Mic)<br/>halClients / tapClients 分离计数<br/>ClientTypeInputTap = 1（只读共享环形缓冲）"]
    end
    subgraph host["com.apple.audio.Core-Audio-Driver-Service.xpc"]
        plugin["ErhaiAOPAudioPlugin.driver（AOP Audio-1）<br/>48→16 kHz 双声道降采样 + 6 s 环形缓冲<br/>CSKeywordAnalyzerNDEAPI（CorealisRTModel）"]
    end
    subgraph system["macOS 音频与语音框架"]
        hal["coreaudiod（HAL / AVVCAggregateDevice 4ch）"]
        cs["corespeechd（第二段确认 / Barge-In / Siri 唤起）"]
        pref["SiriPreferenceExtension（声纹训练）"]
    end
    mic --> dev
    dev -- "kIOMapReadOnly（audioDriverHost 门控）" --> plugin
    dev -- "标准 IOAudio2Device（普通录音）" --> hal
    plugin -- "AudioServerPlugIn XPC（avtc / avte / avto + 2ch 16 kHz 流）" --> hal
    hal --> cs
    hal --> pref
```

| 模块 | 职责 | 边界 | 预计规模 |
| --- | --- | --- | ---: |
| 设备树 `boards/erhai/board.toml` | 在 `[adt.product.audio.u32]` 声明 `supports-always-listening`、`supports-barge-in` 与 `acoustic-id = 44` | 仅声明板级音频能力，不涉及驱动状态 | 3 项属性 |
| 内核驱动 `drivers/soc/audio/Sm8750Audio/` | 为输入设备增加只读分流客户端类型 `ClientTypeInputTap = 1`，将普通 HAL 客户端与 tap 客户端分离计数 | 不包含任何语音检测逻辑，不放宽 `audioDriverHost` 权限门控 | 约 45 行 |
| 用户态插件 `userland/`（`ErhaiAOPAudioPlugin.driver`） | 实现 `AudioServerPlugIn`，发布 2 声道 16 kHz 隐藏设备 `AOP Audio-1`，运行 `CSKeywordAnalyzerNDEAPI` 并在命中后经由环形缓冲提供历史音频 | 仅处理第一段唤醒与 HAL 协议，不接管第二段确认、声纹注册或 Siri UI | 约 450 行 |

## 关键设计

### 只读内核分流：避免常亮橘灯与 TCC 静音

如果用户态守护进程直接通过 CoreAudio 打开 `Mic`，既会受非交互进程的 TCC 静音限制（读到全零样本），又会持续置位麦克风运行状态，导致菜单栏常亮橘色麦克风指示灯。

`Sm8750AudioDevice` 的 `ClientTypeInputTap = 1` 采用以下不变量：

- **复用权限门控**：沿用既有的 `audioDriverHost(owningTask).allowed()` 校验，只允许 `coreaudiod` 及其驱动宿主进程打开。
- **只读共享映射**：`EngineStatus`（扩展 `+0x28` / `+0x30` 的单调写入游标 `inputWriteFrame` / `inputWriteHost`）与 48 kHz 环形缓冲一律以 `kIOMapReadOnly` 映射给 tap 客户端，且拒绝写控制与格式修改。
- **双引用计数分离**：`halClients` 与 `tapClients` 各自维护引用计数；底层 PCM 传输在 `halClients + tapClients > 0` 时保持运行，但 IORegistry 属性 `"is running"` 仅跟踪 `halClients > 0`。因此常驻唤醒监听期间系统不显示麦克风占用指示灯，且普通录音客户端随时可并发启停而不中断唤醒监听。

### 进程外 `AudioServerPlugIn` 的 XPC 封送与同步约定

系统自带 `AppleAOPAudioPlugin.driver` 运行于 `coreaudiod` 进程内，而第三方 `AudioServerPlugIn` 由 Apple 平台二进制 `com.apple.audio.Core-Audio-Driver-Service.xpc` 进程外托管。跨进程交互必须满足四项实机核实的约定：

1. **自定义属性类型声明**：`kAudioObjectPropertyCustomPropertyInfoList` 中 4 字节标量属性必须声明为 `'raww'`，仅 `'avtc'` 与 `'avto'` 声明为 `kAudioServerPlugInCustomPropertyDataTypeCFPropertyList`（`'plst'`）；若把 4 字节整数标为 `'plst'`，`coreaudiod` 在 `AMCP::HAL::pack_property_data` 中调用 `CFGetTypeID` 会触发 `SIGBUS`。
2. **双对象暴露**：`kAudioObjectPropertyCustomPropertyInfoList` 必须在插件对象（`kAudioObjectPlugInObject`）和设备对象上同时暴露，否则 `coreaudiod` 无法完成跨进程属性编解码并返回 `kAudioHardwareUnknownPropertyError`。
3. **`'avtc'` 双向契约**：`AVVoiceTriggerClient::updateVoiceTriggerConfiguration:` 在写入 `'avtc'` 前先注册监听并等待信号量，因此插件完成模型加载后需异步回发一次 `'avtc'` 属性变更通知；`enableVoiceTriggerListening:` 会读回 `'avtc'` 并作为 `NSDictionary` 拷贝，因此读取 `'avtc'` 时必须原样返回收到的配置字典，而非仅返回提取出的二进制模型数据。
4. **IOKit 沙盒声明与安装位置**：在插件 `Info.plist` 中声明 `AudioServerPlugIn_IOKitUserClients = ["IOAudio2DeviceUserClient", "Sm8750AudioUserClient"]` 即可由系统宿主合法打开 `Sm8750AudioUserClient`；正式合入时随系统映像安装于 `/System/Library/Audio/Plug-Ins/HAL/`，可同时消除 `corespeechd` 探测 `/Library/Audio/Plug-Ins/HAL/` 时的沙盒只读路径告警。

### `AID44` 声道对齐与历史音频回放

`AOP Audio-1` 暴露 2 声道 16 kHz `Float32` 输入流（由 VA TX0 双声道 `DEC0` + `DEC1` 经 3:1 降采样写入 6 秒环形缓冲），与 `Speaker` 的 2 声道参考流组成 4 声道 `AVVCAggregateDevice`，精确匹配 `AID44` 的 `InputDSP_2mic_2refs_16KHz`。第一段命中触发 `'avto'` 通知后，`StartIO` 以触发前位置作为 `gIORingAnchor`，并在首次 IO 回调中记录聚合设备时钟基准 `gIOFirstSample`，使 `corespeechd` 按相对偏移连续读取触发前历史音频完成第二段确认。

## 方案对比

| 方案 | 做法 | 评估 |
| --- | --- | --- |
| A. 语音快捷指令 | 使用系统自带[语音快捷指令](https://support.apple.com/guide/mac-help/mchlf4548bb6/mac)触发打开 Siri 的快捷指令 | 绕过原生链路，适合个人临时使用，不适合合入主仓 |
| B. 仅靠 `corespeechd` AP 模式 | 在无 AOP 条件下常开主处理器检测 | 零售版 macOS 27.3.1 已移除 `NonAOP` 策略，`forceVoiceTriggerAPMode` 受 `CSIsInternalBuild()` 限制，不可行 |
| C. 独立第三方唤醒进程 | 使用 [sherpa-onnx](https://k2-fsa.github.io/sherpa/onnx/kws/index.html) 等开源引擎检测后唤起 Siri | 绕过系统声纹、第二段确认与 Barge-In，增加常驻进程与额外模型维护负担 |
| D1. 用户态 `AOP Audio-1` HAL 插件 + 内核只读 tap | 补齐 `/product/audio`（含 `acoustic-id = 44`）、`Sm8750AudioDevice` 只读 tap 及 `ErhaiAOPAudioPlugin.driver` | 完整复用原生设置、声纹训练、第二段确认与 Barge-In；稳态 0.1%–0.3% CPU、功耗增量可忽略、无沙盒放宽，总代码量约 500 行 |
| D2. 内核模拟 `AppleAOPAudioController` | 匹配系统自带 `AppleAOPAudioPlugin.driver`，后端接 ADSP 或主处理器 | 需逆向并长期跟踪私有内核 IOKit UserClient ABI，且高通 ADSP 无法直接运行 Apple `CorealisRTModel` |

## 边界与后续计划

- **不涵盖熄屏/休眠唤醒**：本项目当前固定 `sleep-disabled = 1`，尚无低功耗休眠待机路径；高通 ADSP 无法运行 `CorealisRTModel`，因此当前阶段不做 ADSP 离线唤醒卸载。
- **后续拆分路径**：按 [CONTRIBUTING.md](../CONTRIBUTING.md) 已提交架构设计提案 [issue 671](https://github.com/yzddmr6/onepluspad-2pro-macos/issues/671)，待与维护者对齐边界后拆分为三个可独立编译与验证的小型线性 PR：
  1. `boards/erhai/board.toml` 补齐 `[adt.product.audio.u32]`（`supports-always-listening`、`supports-barge-in`、`acoustic-id = 44`）。
  2. `drivers/soc/audio/Sm8750Audio/` 新增只读输入 tap（`ClientTypeInputTap = 1`）与宿主机 ASan/UBSan 单元测试。
  3. `userland/` 新增 `ErhaiAOPAudioPlugin.driver` 并接入系统映像构建。
