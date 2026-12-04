<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# 一加平板 2 Pro 运行原生 macOS

**你的下一台 Mac，何必是 Mac**

一加平板 2 Pro 直接运行 macOS，支持触控、压感手写笔和磁吸键盘，骁龙 8 至尊版的 CPU 性能介于 Apple M2 与 M3 之间。

[![release](https://img.shields.io/badge/release-v0.1.0_preview-orange)](CHANGELOG.md) ![macOS](https://img.shields.io/badge/macOS-27.3-lightgrey) [![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](LICENSES/)

[亮点](#亮点) · [支持状态](#支持状态) · [安装](#安装) · [常见问题](#常见问题) · [工作原理](#工作原理) · [赞助](#赞助) · [English](README.en.md)

</div>

> **预览版**：部分功能仍在开发中。安装会清除平板上的全部数据，请提前备份，并阅读文末的[免责声明](#免责声明)。

目前支持一加平板 2 Pro（OPD2413）512 GB 版本，内存 12 GB 或 16 GB。

## 亮点

- **原生运行**：XNU 内核直接驱动硬件，不经过虚拟化层；八核 CPU 全部启用，性能与同机 Linux 相当。
- **旗舰性能**：骁龙 8 至尊版，CPU 性能介于 Apple M2 与 M3 之间；Adreno 830 GPU 提供硬件图形加速。
- **触控 macOS**：13.2 英寸 3.4K 触控屏，120 Hz 刷新率。触控 Mac 目前仅见于 Apple 的高端 MacBook Pro。
- **高性价比**：以一台平板的价格，获得支持触控与手写笔的 macOS 设备。
- **移动生产力**：主动笔支持压感与倾斜；磁吸键盘盖集成触控板，支持三指、四指手势，可用于开发、写作与日常办公。
- **三系统共存**：Android、Ubuntu 与 macOS 可安装在同一台设备上，在 Ubuntu 中一键重启即可进入 macOS。
- **完全开源**：内核补丁、驱动与工具链全部开源，外部依赖均锁定版本与校验值，可在本地从源码完整构建。

当前的功能限制见[支持状态](#支持状态)。

实机演示与开发进展发布在小红书 [yzddmr6](https://xhslink.cn/o/7ioJZ8wAado)，欢迎关注。

## 支持状态

✅ 支持　🟡 部分支持　❌ 暂不支持

| 状态 | 功能 | 说明 |
| :---: | --- | --- |
| ✅ | 系统 | macOS 27.3 开发者测试版，开机直接进入桌面；支持运行 arm64 应用，包括 ad-hoc 签名的应用 |
| ✅ | 性能 | 八核 CPU 全部启用；16 GB 内存机型可用约 14.8 GiB |
| ✅ | 存储 | 安装于设备内置存储，数据在重启后保留 |
| ✅ | 显示与图形 | Adreno 830 硬件加速，120 Hz 刷新率；[内置屏幕 HiDPI 缩放](docs/hidpi.md) |
| ✅ | 亮度与旋转 | 支持亮度调节与自动亮度；支持四个方向自动旋转，触控方向随之调整 |
| ✅ | 触控屏 | 支持手指直接操作；文字输入需使用键盘 |
| ✅ | 手写笔 | 支持书写、压感与倾斜；暂不支持在 macOS 下为手写笔充电 |
| ✅ | 键盘盖 | 键盘、媒体键、Caps Lock 指示灯与触控板 |
| ✅ | 触控板手势 | 轻点、拖移、辅助点按、滚动、缩放；三指或四指切换桌面、打开调度中心，四指捏合显示桌面 |
| ✅ | Wi‑Fi | 通过系统 Wi‑Fi 菜单连接 5 GHz WPA2 网络 |
| ✅ | 音频 | 六扬声器播放；内置双麦克风录音，48 kHz 双声道 |
| ✅ | 电池与充电 | 显示电量；原装 67 W SUPERVOOC 充电器与支持 PPS 的 USB PD 充电器经两颗电荷泵直充，其他 USB PD 与 QC 充电器以 9 V 充电；充满后自动停止，充电电压与电流随电芯温度调整。电脑 USB 口供电不足，连接时电量仍会下降 |
| ✅ | 睡眠与唤醒 | 支持电源键、打开键盘盖或定时唤醒，唤醒后 Wi‑Fi 自动重连；合上键盘盖时熄屏 |
| ✅ | 温度保护 | 读取硬件温度，过热时自动降频 |
| 🟡 | 相机 | 通过 ErhaiCamera 应用拍照，前后摄均可用（固定焦点）；暂不支持录像，其他应用无法调用 |
| ✅ | 手电筒 | 在终端运行 `piano-torch on` 开启，`piano-torch off` 关闭 |
| ✅ | 多系统 | 可与 Ubuntu、Android 共存；默认进入 Ubuntu，可从菜单重启进入 macOS |
| ✅ | USB-C 外设 | 支持外接 USB 键盘、鼠标与 U 盘等设备 |
| 🟡 | 蓝牙 | 支持配对 Apple Magic Mouse；暂不支持配对键盘与耳机 |
| 🟡 | 视频播放 | 硬件解码默认关闭，由 CPU 软件解码，可正常播放但功耗较高 |
| ❌ | 外接显示器 | 暂不支持画面输出 |
| ❌ | 深度待机 | 开发中 |
| ❌ | Apple 账户、iCloud、App Store、系统在线更新、FileVault | 依赖 Mac 的安全芯片，本设备不具备 |
| ❌ | x86 应用 | 仅支持 arm64 应用 |

**后续计划**：开机系统选择；深度待机；外接显示器、蓝牙键盘与耳机、手写笔充电。

## 安装

**准备**

- 一加平板 2 Pro（OPD2413）512 GB 版本（内存 12 GB 或 16 GB），已解锁 Bootloader
- x86_64 Linux 主机，已安装 Docker，约 70 GiB 可用磁盘空间
- Apple 账户（免费账户即可），用于从 Apple 开发者网站下载 Xcode SDK 与内核调试套件（KDK），存放位置见[构建](docs/BUILD.md)
- USB-C 数据线

> 安装将**清除平板上的全部数据**（Android、Linux、macOS），请提前备份。

将平板置于 fastboot 模式，并通过数据线连接主机。`DEVICE_SERIAL` 为 `fastboot devices` 显示的序列号。

1. **构建安装包**：`--layout macos` 仅安装 macOS；`--layout dual` 为 Ubuntu 预留同等空间，Ubuntu 需另行安装。

   ```sh
   tools/build bundle --inputs /path/to/inputs --output /path/to/build --layout macos --serial DEVICE_SERIAL
   ```

2. **安装**：不带 `--erase-android` 时仅预览操作，不写入；确认无误后加上该参数执行。安装器在写入前会将分区表与启动分区备份到主机。

   ```sh
   python3 tools/install --serial DEVICE_SERIAL --bundle /path/to/build/bundle-macos \
     --layout macos --work /path/to/private-install --erase-android
   ```

3. **首次启动**：仅安装 macOS 时直接进入桌面，双系统默认进入 Ubuntu。默认账户 `erhai`，密码 `yzddmr6`，请在首次登录后于“终端”中运行 `passwd` 修改。

双系统安装、升级与恢复 Android，见[安装、升级与恢复](docs/INSTALL.md)。

## 常见问题

<details>
<summary><b>支持哪些机型？</b></summary>

一加平板 2 Pro（OPD2413）各版本：

| 版本 | 能否安装 |
| --- | --- |
| 16 GB + 512 GB | 支持 |
| 12 GB + 512 GB | 支持 |
| 8 GB + 256 GB、12 GB + 256 GB | 暂不支持 |

内存容量不影响安装：构建安装包时读取这台平板自己的内存布局，安装器写盘前再核对一次。存储目前只支持 512 GB：安装器按 512 GB 的分区布局规划，其他容量在写入任何内容之前就会被拒绝。海外版 OnePlus Pad 3 型号不同，暂不支持。

安装器会核对机型与分区布局，不符合时拒绝安装，不会写入其他设备。

</details>

<details>
<summary><b>安装是否会清除数据？能否恢复 Android？</b></summary>

会清除 Android、Linux、macOS 的全部用户数据，请提前备份。原厂引导程序、固件与 Android 系统分区保持不变；写入前，安装器会将分区表与启动分区备份到主机。使用该备份运行 `tools/install restore-android` 即可恢复原厂 Android（需重新完成初始设置），见[恢复](docs/INSTALL.md#恢复)。

</details>

<details>
<summary><b>为什么需要自行构建，而不提供预构建镜像？</b></summary>

安装包包含 macOS 系统文件与 Apple 组件，只能由用户在本地从 Apple 获取；此外，内核同时包含 GPL 与 APSL 两种许可的代码，按许可条款，合并后的构建产物不可分发。构建过程全自动，只需一条命令。

</details>

<details>
<summary><b>是否支持 App Store、iCloud 与 Apple 账户？</b></summary>

不支持。这些服务依赖 Mac 的安全芯片与 Apple 安全启动，本设备不具备。应用请从软件官网下载 Apple 芯片（arm64）版本安装，包括仅有 ad-hoc 签名的应用。

</details>

<details>
<summary><b>如何升级到新版本？</b></summary>

构建新版本的安装包后运行 `tools/install update`。升级只替换本项目的内核与组件，不影响用户文件和设置；升级 macOS 版本需要重新安装。见[升级](docs/INSTALL.md#升级)。

</details>

<details>
<summary><b>安装失败或无法启动时如何恢复？</b></summary>

原厂引导程序不会被修改，设备随时可以进入 fastboot。安装中断后，可使用同一工作目录继续执行；如果 macOS 在 3 分钟内未进入桌面，设备会自动重启（双系统时回到 Ubuntu）。见[恢复](docs/INSTALL.md#恢复)。

</details>

完整问答见 [FAQ](docs/FAQ.md)。遇到问题请提交 [Issue](../../issues)；参与开发请阅读 [CONTRIBUTING](CONTRIBUTING.md)；安全问题请见 [SECURITY](SECURITY.md)。

## 工作原理

```text
Linux 主机
│  输入：从 Apple 官方获取的 macOS 系统、SDK、KDK，以及本仓源码
│
├─▶ tools/build    构建安装包（仅供自用，不可分发）
└─▶ tools/install  经 USB 写入 macOS 分区
                       │
                       ▼
一加平板 2 Pro 启动
│  原厂引导程序（XBL → ABL，已解锁，不作修改）；原厂 Gunyah 虚拟化层保留在 EL2
│
├─▶ Ubuntu：双系统时默认进入
│
└─▶ 板级 UEFI：仅安装 macOS 时直接进入，双系统时从 Ubuntu 菜单“重启到 macOS”进入；从 ESP 分区读取 BOOT.BIN
     └─▶ DarwinBoot：加载内核与驱动，按板级参数生成设备树
          └─▶ XNU 内核：Apple 开源内核与本项目补丁，运行于 EL1
               └─▶ 原生驱动：显示、GPU、存储、触控、手写笔、键盘、Wi‑Fi、音频、传感器、电源、相机
                    └─▶ macOS 桌面

存储分区：Android │ Linux（双系统时）│ macOS：ESP · 系统卷 · Data
```

驱动参照本机型的主线 Linux 移植 [linux-sm8750](https://github.com/yzddmr6/linux-sm8750) 实现；macOS 系统文件在本地从 Apple 官方获取并组装。详见[架构](docs/ARCHITECTURE.md)。

## 赞助

将 macOS 移植到全新的移动平台，需要从零实现内核补丁与设备驱动，并在真机上反复调试验证，难度和工作量都很大。本项目由作者独立开发与维护，如果它对你有帮助，欢迎通过捐赠为项目加速。完全自愿，感谢支持。

感谢每一位捐赠者的支持，名单见[捐赠者名单](SPONSORS.md)。

技术文章发布于公众号「熵减矩阵」。

<div align="center">
<table>
<tr><th>微信赞赏</th><th>公众号：熵减矩阵</th></tr>
<tr>
<td align="center"><img src="docs/images/sponsor-wechat.png" height="260" alt="微信赞赏码"></td>
<td align="center"><img src="docs/images/wechat-official-account.png" height="260" alt="公众号：熵减矩阵"></td>
</tr>
</table>
</div>

## 致谢

本项目使用了以下项目的代码或设计：UniXNU、Leo Zhang 的 UniXNU-xiaomipad8pro、Droid-VM、Mesa（Turnip）、SunUEFI，以及多个 SM8750 设备的社区移植。完整来源与许可见 [NOTICE](NOTICE)。

## 许可

原创代码采用 BSD-2-Clause-Patent，XNU 补丁采用 APSL-2.0，取自 Linux 的代码采用 GPL-2.0-only，Mesa/Turnip 补丁采用 MIT，项目图片采用 CC-BY-4.0。以各文件的 SPDX 标识为准，全文见 [LICENSES/](LICENSES/)，第三方来源与随仓原厂固件的说明见 [NOTICE](NOTICE)。本仓库仅发布源码，构建产物不可分发，原因见 [FAQ](docs/FAQ.md)。

## 免责声明

<details>
<summary>下载、构建、安装或使用本项目，即表示你已阅读并同意以下条款（点击展开）</summary>

- 本项目是实验性的预览版，按“现状”提供，不附带任何明示或默示的担保，包括但不限于适销性、特定用途适用性和不侵权的担保。
- 解锁 Bootloader、重新分区和安装第三方系统都有风险，可能导致数据全部丢失、平板无法启动、失去保修，或带来其他损失。你需要自己判断是否接受这些风险，并在安装前自行备份。
- 无论在什么情况下，作者和贡献者都不对因安装或使用本项目而产生的任何直接或间接损失承担责任，也不提供售后支持。
- 不同意这些条款，请不要安装。
- 本项目与 Apple、Qualcomm、OnePlus 都没有关联，也没有得到它们的认可。macOS 是 Apple Inc. 的商标。本仓库不包含、也不分发 Apple 的二进制文件和 macOS 系统文件；系统文件由你在本地从 Apple 获取，使用时须遵守 Apple 的软件许可协议，是否符合由你自己确认。

</details>
