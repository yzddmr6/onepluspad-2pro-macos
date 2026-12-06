<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 常见问题

[English](FAQ.en.md)

## 支持哪些机型

一加平板 2 Pro（OPD2413）各版本：

| 版本 | 能否安装 |
| --- | --- |
| 16 GB + 512 GB | 支持 |
| 12 GB + 512 GB | 支持 |
| 8 GB + 256 GB、12 GB + 256 GB | 暂不支持 |

内存容量不影响安装：构建安装包时读取这台平板自己的内存布局，安装器写盘前再核对一次。存储目前只支持 512 GB：安装器按 512 GB 的分区布局规划，其他容量在写入任何内容之前就会被拒绝。海外版 OnePlus Pad 3 型号不同，暂不支持。

Bootloader 要先解锁。安装器核对机型和 project ID，别的设备都会被拒绝。请不要在别的设备上运行它。

别的 SM8750 设备也不能直接装。代码把芯片通用的部分和每块板子的部分分开了，移植到别的设备要写这块板子的参数和驱动，见[架构](ARCHITECTURE.md)和[参与贡献](../CONTRIBUTING.md)。

## 会清空数据吗，能装回 Android 吗

会清空。安装要重新分区：Android 的 `userdata` 在四种布局里都缩到 16 GiB 并擦除，`metadata` 擦除，后面的空间分给 macOS（`linux-macos` 和 `android-linux-macos` 形态另均分一半给 Linux），Android、Linux、macOS 的用户数据都会丢失。原厂引导程序和固件、Android 系统分区、B 槽、vbmeta、persist 和校准分区不动，完整清单见[准备](INSTALL.md#准备)。安装器只备份分区表和启动分区，不备份你的文件，请先自己备份。

能装回。写盘之前，安装器把安装前的分区表和原厂 Android 的三个启动分区存到电脑上的 `--work/backup/`。`tools/install restore-android` 用它们还原分区表和原厂 Android，会再擦一次 `userdata` 和 `metadata`；已擦掉的 Android 文件和之前的 Linux、macOS 文件系统找不回来。为此要保留整个 `--work` 目录和安装包，Bootloader 保持解锁。步骤见[恢复 Android](INSTALL.md#恢复-android)。

## 为什么要自己构建，不提供下载

构建产物（`BOOT.BIN`、内核集合、系统卷、安装包）不能分发：

- 它们含 Apple 的文件。macOS 的系统文件、SDK 和内核调试套件都由你在本地从 Apple 获取，受 Apple 的软件许可协议约束；本仓库不包含、也不分发 Apple 的文件，是否符合 Apple 的许可由你自己确认。
- 它们把许可互不兼容的代码链在了一起。几个取自 Linux 的驱动是 GPL-2.0-only，编进内核集合后和 APSL-2.0 的 XNU、Apple 自己的内核扩展链接在一起，这样的组合不能再分发；具体文件列在 [NOTICE](../NOTICE)。
- 安装包按这台平板的内存表构建，安装和升级前会和平板实际的内存表比对，不符就拒绝。

所以本仓只发源码和型号通用的原厂固件，每个人在自己的电脑上构建，只给自己的平板用，所需环境见[准备](INSTALL.md#准备)。

## 能用 App Store 和 iCloud 吗

不能。Apple 账户、iCloud、App Store 和 FileVault 都依赖 Mac 的安全芯片和 Apple 的安全启动。这台平板没有 Apple 的安全芯片，内核也是本项目自己编译的，见[安全说明](../SECURITY.md)，所以这些都用不了。

系统在线更新也用不了：系统是在你的电脑上按固定的 macOS 版本组装的。本项目适配新的 macOS 版本后，需要重新安装才能换版本；[升级](INSTALL.md#升级)只更新本项目自己的组件。

应用可以从开发者的网站下载 arm64 版本安装，包括只有 ad-hoc 签名的应用。x86 应用不能运行。

## 默认账户和密码是什么

账户 `erhai`，密码 `yzddmr6`，是管理员。开机跳过设置向导，自动登录进桌面。

装好以后请在“终端”里运行 `passwd` 改掉这个密码。也可以在构建时用 `--recipe /path/to/private.toml` 换成自己的账户设置，见[构建](BUILD.md#完整桌面构建)。构建输出里有账户数据，请留在自己的电脑上。

## 装坏了怎么救

安装器出错就停下，不重试写盘；写盘之前已经把分区表和启动分区备份到电脑上的 `--work`。按平板现在的样子处理：

- **完全没有反应**：长按电源键强制重启，再进 fastboot，方法见[准备](INSTALL.md#准备)。
- **不知道停在哪**：在 fastboot 下运行只读的 `tools/install inspect`，它打印当前分区表，不写盘，见[平板开不了机](INSTALL.md#平板开不了机)。
- **安装中途停下**：分区表还没改，就刷回备份的 `boot_a`，回到原来的系统；分区表改好了，就用同一个安装包和同一个 `--work` 运行 `resume` 续跑；分区表没写完整时，不要再写任何分区，按[安装中途停下](INSTALL.md#安装中途停下)处理。
- **装好后进不了桌面**：启动守卫在开机 180 秒时复位，尝试计数连续两次未清零时，`UniXNU.efi` 会自动尝试 `BOOT.PREV.BIN` 与 `UniXNU.prev.efi` 并停在菜单等待选择（也可以开机按住音量键打开菜单选 `Fastboot` 或其他系统）。刚升级完出的问题，也可以用旧安装包再运行一次 `update` 换回旧版本。
- **想回原厂 Android**：运行 `restore-android`，见[恢复 Android](INSTALL.md#恢复-android)。

自己解决不了时，保留整个 `--work` 目录，提 Issue 并附上安装器的完整输出，见[怎么取日志](#怎么取日志)。

## 哪些不能用，有哪些限制

不能用：

- Apple 账户、iCloud、App Store、系统在线更新，原因见[上文](#能用-app-store-和-icloud-吗)；
- FileVault 磁盘加密；
- x86 应用。

已知限制：

- 安装器只支持 512 GB 的机型。
- 4K 视频、VP9 和 AV1 视频以及锁屏的航拍壁纸由软件解码，比较耗电，见[下一问](#为什么-4k-视频和锁屏航拍很耗电)。

计划中的，按大致先后排列，不承诺具体版本：深度待机；外接显示器、给手写笔充电；4K、VP9 与 AV1 视频的硬件解码。

## 为什么 4K 视频和锁屏航拍很耗电

1080p 及以下的 H.264、HEVC 视频由硬件解码。4K 视频、VP9 和 AV1 编码的视频，以及 Chrome 158 及更早版本里的视频，目前仍由 CPU 软件解码，比原生 macOS 耗电。

锁屏的航拍壁纸是 4K HEVC 视频，同样由软件解码。想省电，可以在“系统设置”里把墙纸换成静态图片，屏幕保护程序也不选航拍。

## 装完和原生 macOS 有哪些设置不同

只改了不得不改的：

| 设置 | 这里 | 原因 |
| --- | --- | --- |
| 开机设置向导、键盘设置助理 | 跳过 | 装完开机就能直接用 |
| 界面语言、输入法 | 简体中文，另开简体拼音（默认仍是 ABC） | 跳过了本该选语言的设置助理，所以默认用中文；可在“系统设置 → 通用 → 语言与地区”和“键盘 → 输入法”里改 |
| 自动登录 `erhai`，管理员 | 开 | 同上 |
| 账户的 SecureToken | 不启用 | 平板没有 Apple 的安全芯片，启用后改不了密码 |
| 锁屏延时 | 多了一项系统配置 | 没有安全芯片时系统会一熄屏就锁屏；有了这一项，锁屏按原生的延时 |
| 后台服务 watchdogd、PerfPowerServices、AppSSODaemon、cryptexd、apsd、msrpc.* | 关闭 | 这台平板上没有它们要用的硬件或服务，开着只会反复报错 |
| 默认媒体路由服务 audiomxd | 按系统默认启动 | Safari 播放带音轨的视频时需要向它查询默认媒体路由 |

壁纸、屏幕保护程序、唤醒时要不要密码和 Spotlight 都和原生一样。安全方面的不同见[安全说明](../SECURITY.md)。

## 怎么看版本

- 终端运行 `ioreg -p IODeviceTree -n chosen -r -l`：`system-firmware-version` 是项目版本和 12 位提交号，`firmware-version` 是 DarwinBoot 和 UEFI 的钉住提交。
- `uname -v` 显示内核的项目版本和作者。项目的 kext 和相机应用的 Info.plist 也带项目版本和版权。
- `/Library/Application Support/onepluspad-2pro-macos/` 里的 `VERSION` 记着项目版本、提交号和 UTC 构建日期；同一目录还有项目和各组件的声明与许可（`NOTICE`、`LICENSE`、`LICENSES`、`components`）。这个目录和项目的应用、工具一样在 `BOOT.BIN` 里，随升级一起换；要确认当前载入的内核，看上面两条。

项目版本只有一个来源，是源码根目录的 `VERSION`；提交号是构建时仓库的 Git 提交，不包含本地没提交的改动。构建时可以用 `SOURCE_DATE_EPOCH` 固定构建日期。

## 怎么取日志

提 Issue 时请附上版本、安装形态（`--layout`）、复现步骤和相关的日志：

- **版本**：在终端运行 `ioreg -p IODeviceTree -n chosen -r -l`，复制 `system-firmware-version` 一行；或者附上 `/Library/Application Support/onepluspad-2pro-macos/VERSION` 的内容。
- **系统日志**：问题出现后尽快运行 `log show --last 10m --style compact > ~/Desktop/system-log.txt`，附上这个文件。
- **应用崩溃**：崩溃报告在 `/Library/Logs/DiagnosticReports` 和 `~/Library/Logs/DiagnosticReports`。
- **内核日志**：`sudo dmesg > ~/Desktop/kernel-log.txt`。
- **安装或升级出错**：附上 `tools/install` 在终端里的完整输出。不要附上 `--work` 里的备份文件。

附上之前去掉序列号、Wi‑Fi 名称、账户等个人信息。安全问题不要公开提 Issue，见[安全说明](../SECURITY.md)。

## 随仓的原厂固件从哪来，有什么权利

仓库的 `firmware/vendor/erhai/` 等处带有一些原厂文件：UEFI 配置、Adreno GPU 固件、Iris 视频解码固件、WCN7860 Wi‑Fi 固件、触控固件、功放和传感器配置、屏幕亮度配置。它们原样取自一加平板 2 Pro 的官方完整更新包 `OPD2413_11.C.34_1340_202607031844`，每个文件的来源分区、成员路径和 SHA-256 记在 [pins/stock-license-status.lock.toml](../pins/stock-license-status.lock.toml)，更新包的 SHA-256 记在同一文件的 `archive_sha256`。

这些文件标为 `LicenseRef-OnePlus-C34-Stock`。它只记录来源，不是许可，不授予任何权利：文件仍归一加、高通和它们的许可方所有，原来的条款照旧适用。我们没有找到允许再分发的许可；知道来源和哈希也不等于有权再分发。其中 Adreno 的 `gen80000_gmu.bin` 另适用高通随 linux-firmware 发布的许可 `LicenseRef-LICENSE.qcom`。

随仓提供它们，是因为每台一加平板 2 Pro 的这些文件都一样，这样每个用户不用自己下载整个更新包再提取。每台设备不同的校准、身份数据和凭据都不在仓库里，由安装器在你的平板上读取。权利人反对分发时，可以提 Issue 要求移除，我们会移除；这些文件仍可以从上面的更新包里取得。全文见 [LICENSES/LicenseRef-OnePlus-C34-Stock.txt](../LICENSES/LicenseRef-OnePlus-C34-Stock.txt)。
