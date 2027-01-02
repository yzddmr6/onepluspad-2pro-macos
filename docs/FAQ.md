<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 常见问题

[English](FAQ.en.md)

[安装之前](#安装之前) · [安装、更新和启动](#安装更新和启动) · [应用和账户](#应用和账户) · [键盘和手写笔](#键盘和手写笔) · [充电、温度和外接显示器](#充电温度和外接显示器) · [限制、设置和日志](#限制设置和日志)

## 安装之前

### 支持哪些机型

只支持三个型号：一加平板 2 Pro（OPD2413）、OPPO Pad 4 Pro（OPD2409）和 OnePlus Pad 3（OPD2415），8 GB、12 GB 和 16 GB 内存、256 GB 和 512 GB 存储都可以装，刷了海外版 OxygenOS 的也可以。要求的完整清单见[准备](INSTALL.md#准备)。

三个型号是同一块主板，用同一个 `installer.img`，安装器自己认出型号、容量和内存。电脑路线构建时，OPD2409 加 `--model opd2409`，OPD2415 加 `--model opd2415`。装好以后，“关于本机”里的机型名都是 OnePlus Pad 2 Pro。

- **别的平板和手机**不能装，也没有适配计划，例如一加平板 3 Pro、OPPO Pad 5 Pro、一加平板 2、一加 Ace 6。它们的芯片或主板不同，启动、分区参数和驱动都要重做；想自己移植的，见[架构](ARCHITECTURE.md)和[参与贡献](../CONTRIBUTING.md)。
- **自己扩容过内存或存储的**不在支持范围内。安装器不按内存大小拒绝，内存表每次开机按引导程序报告的内存算，存储按实际的分区表使用；不建议为了装 macOS 去扩容。
- **认出的型号和实际的不同**：安装器按原厂分区表认型号。有的一加平板 2 Pro 带着 OPD2409 的分区表，会认成 OPPO Pad 4 Pro，两者只有显示的名称不同。从电脑刷过 OPD2413 整包的 OnePlus Pad 3 会认成 OPD2413，Wi‑Fi 用的是 OPD2413 的射频文件，信号可能受影响。两种都可以照常安装，分区不会写错位置。

### 会清空数据吗，能装回 Android 吗

会清空，也能装回。全新安装会清空 Android、Linux 和 macOS 的全部用户数据，安装器只备份分区表和启动分区，见[安装](INSTALL.md#安装)。

装回原厂 Android：在安装环境里选“恢复 Android”，安装器用 ESP 上的备份还原，会再擦一次 Android 数据，见[恢复 Android](INSTALL.md#恢复-android)。想从电脑线刷原厂整包的，也先做这一步，让分区表回到原厂的样子。Bootloader 保持解锁。从电脑安装的平板用电脑上 `--work` 里的备份运行 `tools/install restore-android`。

### 能自己定各系统的大小吗，装好以后还能改吗

能。全新安装时，选好布局后点“调整大小”，拖动分隔条或输入数字，给 Android 和 Ubuntu 各留多少自己定，其余归 macOS；不调整时 Android 只有 16 GiB，见[布局](INSTALL.md#布局)。

装好以后，启动菜单的“安装与更新”里有“给 macOS 更多空间”，从 Ubuntu 或 Android 划出空间，macOS 的数据保留；从 Android 划出会清空 Android 的应用和数据，见[给 macOS 更多空间](INSTALL.md#给-macos-更多空间)。要给 Ubuntu 或 Android 增加，只能全新安装。

自己另建过分区的，更新和“重装 macOS”照常可用，那些分区不动；全新安装、“给 macOS 更多空间”和“恢复 Android”要改分区表，先备份并删掉那些分区。

### 没有 Linux 电脑能装吗

能。安装在平板上完成，电脑只运行一次 `fastboot boot installer.img`，Windows、macOS 和 Linux 上 Google 的 platform-tools 都可以，之后下载、组装和写盘都由平板自己做，见[安装](INSTALL.md#安装)。平板要连能上网的 Wi‑Fi。

只有电脑路线（预置文件、源码构建）要 x86_64 Linux，见[构建](BUILD.md)。

### 为什么不提供系统镜像下载

本项目只发布源码、安装环境 `installer.img` 和不含 Apple 文件的预构建包。Apple 的文件由平板在安装时自己从 Apple 的服务器下载，内核集合、系统盘和启动载荷在平板上就地组装，所以没有可供下载的系统镜像。

组装出的系统（`BOOT.BIN`、内核集合和系统盘）不能分发：

- 它们含 Apple 的文件。macOS 的系统文件由你在本地从 Apple 获取，受 Apple 的软件许可协议约束；本仓库不包含、也不分发 Apple 的文件，是否符合 Apple 的许可由你自己确认。
- 它们把许可互不兼容的代码链在了一起。几个取自 Linux 的驱动是 GPL-2.0-only，编进内核集合后和 APSL-2.0 的 XNU、Apple 自己的内核扩展链接在一起，这样的组合不能再分发；具体文件列在 [NOTICE](../NOTICE)。

Release 的预构建包不含 Apple 文件，也没有和 Apple 内核扩展链接过；平板上的安装器和电脑路线的 `--prebuilt auto` 都用它。预构建包里有什么、怎样核对，见[架构](ARCHITECTURE.md#预构建包)。

## 安装、更新和启动

### 进不了 fastboot，或者 fastboot 一闪就回到 Android

先拔掉数据线，按[进入 fastboot](INSTALL.md#进入-fastboot)里的按键进去，再用一根 USB 2.0 的数据线连电脑；还不行就换一个接口、一台电脑。

- **ColorOS 17、OxygenOS 17**：原厂引导程序不提供 bootloader fastboot，换线没有用。先用官方的降级包回到 ColorOS 16（会清空数据），确认活动槽是 A，再来安装。Bootloader 还没解锁的，不要升级到 17。
- **只能进 fastbootd**（`fastboot getvar is-userspace` 显示 `yes`，`fastboot reboot bootloader` 之后也一样）：不能安装。不要在 fastbootd 里把 `installer.img` 刷进任何分区。
- **不要单独刷写 `abl` 等引导程序分区**，刷错后平板可能再也开不了机。
- **已经装好 macOS 的**，更新不需要 fastboot，在桌面上或者从启动菜单更新，见[升级](INSTALL.md#升级)。

### 安装器说 Android 在 B 槽，或者系统更新没有完成

两种情况下都还没有写入任何内容，处理好再来安装：

- **`Android is in slot B`**：A 槽的启动分区是旧版本，装完后 Android 会黑屏。启动 Android，用“本地安装”装一次同版本的完整包，让系统换到 A 槽；装更新的版本也可以，但不要升级到 17。不要用 `fastboot --set-active=a` 代替，它只切换槽，不更新启动分区。
- **`Android has not finished a system update`**：更新的一部分还在 `userdata` 里，擦掉以后 Android 起不来。启动 Android，等更新完成。

两条只针对含 Android 的全新安装。只装 macOS、更新和“重装 macOS”不受影响；自制系统的 vbmeta 没有描述系统分区或者关了校验时，不作这个判断。

### 启动菜单里选 Android 后黑屏，进不了 Android

Android 在 B 槽，而启动菜单启动的是 A 槽，那里的启动分区是旧版本。安装之前 Android 就在 B 槽，或者装好以后在 Android 里[接收过系统更新](INSTALL.md#不要接收-android-的系统更新)，都会这样。macOS 不受影响。

- **现在要用 Android**：[进入 fastboot](INSTALL.md#进入-fastboot)，运行 `fastboot --set-active=b` 和 `fastboot reboot`。回到启动菜单和 macOS 时把 `b` 换成 `a`。两边的数据都不动。切回 `a` 以后，引导程序只启动它 7 次，下一次更新会解除这个限制；中途停在 fastboot 的，见[下文](#开机停在-fastboot或者没有启动菜单直接进了-android)。
- **想从菜单启动它**，要重新安装，两边的数据都会清空：先备份，[恢复 Android](INSTALL.md#恢复-android)，在 Android 里用“本地安装”装一次完整包，让系统换到 A 槽，再全新安装。

### 平板上更新失败，或者没有“检查新版本”

1.3.0 起在桌面上更新失败的，先再点一次“更新…”，已经下载的部分还能用；平板马上又回到桌面的，从启动菜单更新一次，见[在平板上更新](INSTALL.md#在平板上更新)。

仍然不行，或者版本更旧的，用电脑更新一次就好，数据全部保留：下载最新 Release 的 `installer.img`，[进入 fastboot](INSTALL.md#进入-fastboot)，运行 `fastboot boot installer.img`，在欢迎屏选“更新到 N”。不要选“全新安装”和“重装 macOS”，它们会清空 macOS。以后就只用平板。

下面几种是平板上旧的安装环境造成的，再试多少次都一样：

- 停在“检查设备”，报 `Wrong board project ID`：1.0.0 和更早的安装环境。
- macOS 能正常使用，欢迎屏上却写着“上次没有装完”，没有“检查新版本”按钮：1.2.0 和更早的安装环境。
- 自己另建过分区，报 `Unrecognized partition layout`：1.2.0 和更早的安装环境。
- 安装界面黑屏：1.2.0 和更早的安装环境。

**状态栏面板的版本号写着“上一版”**：新版本连续两次启动失败，平板自动改用了上一版，数据不受影响，再更新一次即可。1.3.0 起才有这项回退。

**更新完成，版本号却没变**：从 1.2.0 或更早的版本在启动菜单里更新，要进两次“安装与更新”，第一次只换安装环境，第二次选“更新到 N”，见[在平板上更新](INSTALL.md#在平板上更新)。

### 更新后每次登录都要等五分钟

如果更换 macOS 版本后，每次登录都要等约五分钟才进桌面，先别重装。项目的启动监测程序会结束卡住的 `UserAccountUpdater`，但它启动的媒体服务迁移工具可能还在等钱包服务答复。下面只处理在 macOS 27.3.1（26C91）上实测过的这一种情况。

进入桌面后，在受影响账户的“终端”里运行，输出留在本机：

```sh
sw_vers -buildVersion
ps -axo uid=,pid=,etime=,comm= | awk -v u="$(id -u)" '$1 == u && $NF ~ /\/(AMSDataMigratorTool|accountsd|passd)$/'
log show --last boot --style compact --predicate 'process == "passd" AND eventMessage CONTAINS "asked to respond to account update"'
```

只在版本为 `26C91`、三个进程各有一行时继续。第二列是 PID。确认本次迁移期间的日志里，`passd[数字:…]` 的数字与当前用户的 `passd` PID 相同。用 `AMSDataMigratorTool` 和 `accountsd` 的 PID 分别替换下面的 `MIGRATOR_PID` 和 `ACCOUNTSD_PID`，采样两次。

```sh
sample MIGRATOR_PID 1 -file /dev/stdout | awk '/Call graph:/{p=1} /Total number in stack|Binary Images:/{exit} p'
sample ACCOUNTSD_PID 1 -file /dev/stdout | awk '/Call graph:/{p=1} /Total number in stack|Binary Images:/{exit} p'
```

两次采样都要看到下面两条调用链。每条链的函数要在同一线程的同一分支上。

- `AMSDataMigratorTool` 的 `AMSCommerceMigrator` 等在 `AMSPromise`，还没有进入 `_migrateiTunesInformation`。
- `accountsd` 从 `_saveWithError:` 经 `PKPassLibrary noteACAccountChanged:` 等在 `WAITING_FOR_A_SYNCHRONOUS_REPLY`。

**任一项不符、命令出错，或正在使用钱包或 Apple Pay，都停在这里。** 符合时，通知当前用户的钱包服务退出一次，让系统按需重新启动它。

```sh
launchctl kill SIGTERM "gui/$(id -u)/com.apple.passd"
```

检查这次迁移有没有完成：

```sh
log show --last boot --style compact --predicate 'process == "AMSDataMigratorTool" AND eventMessage CONTAINS "Finished AppleMediaServices data migration"'
defaults read com.apple.AppleMediaServices AMSLastMigratedBuildVersion
sw_vers -buildVersion
```

如果完成记录的 PID 是原来的 `AMSDataMigratorTool`，且后两条命令输出一致，就保存工作、重启验证登录。

没有完成记录时，重新核对进程、日志和采样。只有原迁移进程已走到 `_migrateiTunesInformation` 的 `saveVerifiedAccount`、新 `passd` 的 PID 对应的请求晚于第一次 `SIGTERM`、且 `accountsd` 再次卡在上述调用链时，才再发一次 `SIGTERM` 并核对结果。没有进展或仍未完成就停下，[报告问题](#怎么取日志)。不要停用钱包服务或手改迁移版本。

### 平板连不上 GitHub 或下载很慢怎么办

安装时，平板从 GitHub 下载约 110 MiB，从 Apple 的服务器下载约 13 GiB。GitHub 慢或连不上时，按顺序试：

- 在确认屏的“GitHub 文件的下载来源”里保持“自动”，勾选“允许第三方镜像加速”。安装器给 GitHub 和内置的几个公开镜像各测一次速度，用最快的，中途断了换下一个，接着已下载的部分继续。镜像由他人运营，所以不勾选就只用 GitHub；从哪里下载的文件都用 SHA-256 核对，对不上就丢掉。Apple 的文件始终从 Apple 下载；
- 换一个能访问 GitHub 的网络，例如开着代理的电脑、手机共享出来的热点；
- 在电脑、手机上运行代理软件并允许局域网连接，在安装器 Wi‑Fi 屏的“HTTP 代理（可选）”里填它的地址和端口，例如 `192.168.1.10:7890`，所有下载都经过它。只支持 HTTP 代理，多数代理软件的 HTTP 端口或混合端口都可以。

在 macOS 桌面上更新时，镜像的选项在确认窗口里，叫“允许第三方 GitHub 镜像加速”；下载也会使用“系统设置”里的 HTTPS 代理。校验值始终从 GitHub 取，完全连不上 GitHub 时仍要换网络或使用代理。

安装器里，下载开始以后也可以换：点进度屏上的“更换网络或下载来源”，已经下载的内容还能用。检查更新失败时，提示下面有“更换网络或代理”。Wi‑Fi 屏提示网络没有提供 DNS 的，填一个按 IP 地址写的 HTTP 代理，域名由它解析。

### 开机停在 fastboot，或者没有启动菜单、直接进了 Android

已经装好 macOS 的平板，[进入 fastboot](INSTALL.md#进入-fastboot) 后运行下面两条命令就能恢复，数据和 `boot_a` 不受影响：

```sh
fastboot --set-active=a
fastboot reboot
```

启动菜单在 A 槽的 `boot_a` 里，引导程序不启动 A 槽时就看不到它。原因可以从 `fastboot getvar current-slot` 和 `fastboot getvar slot-unbootable:a` 看出来：

- **当前是 `a`，`slot-unbootable:a` 是 `yes`**：平板停在 fastboot，`fastboot boot installer.img` 也报 `Load Error`。从电脑写 `boot_a`，或者切换过活动槽，会清掉 A 槽“启动成功”的标记，没有它时引导程序只启动 A 槽 7 次。
- **当前是 `b`**：每次开机直接进原厂 Android。有用户从启动菜单进过一次 Android 之后，活动槽就变成了 B。

恢复后 A 槽又能启动 7 次。之后[更新](INSTALL.md#升级)一次，或者从启动菜单进一次 Android 的桌面，都会重新写上“启动成功”的标记，不再计数。

### 把 installer.img 刷进了 boot，平板反复回到安装界面

把原厂的 `boot.img` 写回 `boot_a` 就能恢复，需要一台电脑。`installer.img` 只用 `fastboot boot` 从内存启动，不刷进任何分区；刷进 `boot_a` 就盖掉了原厂的启动镜像，安装器因此报 `boot_a holds the RAM installer` 并停下。

1. 准备原厂 `boot.img`：刷之前做的备份，或者从完整包里取出。它的版本必须和平板上的 Android 完全相同，否则 Android 可能没有 Wi‑Fi 或者起不来。
2. [进入 fastboot](INSTALL.md#进入-fastboot)，运行：

   ```sh
   fastboot flash boot_a boot.img
   fastboot reboot
   ```

3. 进到 Android 以后，再用 `fastboot boot installer.img` 安装。

### 装坏了怎么救

再运行一次 `fastboot boot installer.img`，中断的安装从停下的地方接着做。本项目不改动原厂引导程序，安装器出错就停下，写盘之前已经把分区表和启动分区备份到 ESP 上。

按平板现在的状态，在[恢复](INSTALL.md#恢复)里找对应的一节；出错屏怎么看见[出错时](INSTALL.md#出错时)。自己解决不了时，带上出错屏的原因和 `EFI/erhai-installer/install.log` 提 Issue，见[怎么取日志](#怎么取日志)。

### 默认账户和密码是什么

安装时可以设置自己的管理员账户；选“使用默认账户”时，账户是 `erhai`，密码 `yzddmr6`，也是管理员。开机跳过设置助理，自动登录进桌面。

用了默认账户的，装好以后请在“终端”里运行 `passwd` 改掉密码。电脑路线可以在构建时用 `--recipe` 换成自己的账户设置，见[构建说明](BUILD.md#自定义账户与文件)。构建输出和安装包里有账户数据，请留在自己的电脑上。

### 能更新 macOS，或者自己选 macOS 版本吗

不能在“系统设置”里更新，也不能自己选。本项目的每个版本只配一个 macOS 版本，内核和驱动都按它做，换成别的启动不了。

新的 macOS 随本项目的新版本提供，更新时连 macOS 一起换，数据保留，见[换 macOS 版本](INSTALL.md#换-macos-版本)。所以系统不用红点和通知提示有新的 macOS；XProtect 等安全数据照常在后台更新。

## 应用和账户

### 登录了 Apple 账户，隔空投送和“接力”能用吗

隔空投送能用，不用退出账户。“接力”、通用剪贴板、iMessage 和短信转发不能用。登录账户后打开“家庭”，只有背景，看不到家庭和配件。

- **隔空投送**：两边都设为“所有人”，在附近的设备里点对方就发，对方点“接受”。macOS 27 默认用 6 位配对码认设备，两台设备登录同一个账户时改查 Apple 服务器上的账户设备列表；进这份列表需要安全隔区出具的出厂硬件证明，这台平板没有，所以本项目默认关掉配对码。
- **不能用的几项**只认这份列表里的设备，本机的设置改变不了。

要改回配对码，在“终端”里运行下面的命令，再重启。改回后，对方登录同一个账户时互相看不到。

```sh
sudo defaults write /Library/Preferences/com.apple.Sharing PINPairingAirDrop -bool true
```

### 能用 App Store 和 iCloud 吗

可以。Apple 账户、App Store 和基础 iCloud 服务（推送、日历、查找、iCloud 云盘等）都能用。平板没有 Apple 的安全芯片，依赖它的 iCloud 高级数据保护和 FileVault 不支持。

登录时提示“验证失败，发生未知错误”的，先暂时关掉代理和 VPN，再登录一次。

### App 加不进“辅助功能”权限怎么办

到“系统设置 → 隐私与安全性 → 系统与App保护覆盖”，点“+”，在“最近请求”里选这个 app 或者用“选取App…”找到它，再选“覆盖系统保护”。把图标拖进列表没有反应时，也用“+”添加。

这是 macOS 27.3 的新规则，Mac 上也一样：没有 Apple 辅助技术资格的 app（例如菜单栏管理、窗口管理和 Computer Use 一类）请求这项权限时，系统不再弹窗，也不把它放进“辅助功能”列表。这样的 app 能看到和控制所有内容，只给信得过的。

### 为什么 iPhone 和 iPad 应用下载了打不开

App Store 里“为 iPhone 设计”和“为 iPad 设计”的应用带有 Apple 的加密，解开它的密钥只在 Apple 芯片里，所以能下载但打不开，软件上没有办法解决。请用它的 Mac 版，或者在浏览器里用网页版。

### 装不了 Rosetta，Intel 应用能运行吗

不能。只有 Intel（x86_64）版本的应用打不开，系统里没有 Rosetta 2，也没有支持它的计划。

请从开发者的网站下载标着 Apple 芯片（Apple silicon、arm64）或通用（Universal）的版本，只有 ad-hoc 签名的也可以。已经下载的，在访达里选中它，按 Command-I，“种类”一行只写着 Intel 的就不能运行。

### 官网只有 Intel 版安装程序，例如 Steam，怎么装

Steam 本身有 Apple 芯片版，只是官网 `steam.dmg` 里的启动程序还是 Intel 版，所以打开时要求安装 Rosetta。Valve 自己的更新服务器上有通用版的启动程序。先从“应用程序”里删掉官网的那一个，再在“终端”里运行：

```sh
cd ~/Downloads
valve=https://client-update.steamstatic.com
curl -fo steam.zip "$valve/$(curl -fs $valve/steam_client_osx | grep -o 'appdmg_osx\.zip\.[0-9a-f]*')" &&
  unzip -o steam.zip && tar -xf SteamMacBootstrapper.tar.gz &&
  spctl -a -vv Steam.app && mv Steam.app /Applications/
```

`spctl` 核对 Apple 的公证和开发者签名，通过时显示 `accepted` 和 `origin=Developer ID Application: Valve Corporation (MXGJJ98X76)`，Steam 才会移进“应用程序”；显示的不是这两行，就不要打开。第一次打开时 Steam 先更新自己，再出现登录窗口。只有 Intel 版的 Mac 游戏和 Windows 游戏仍然不能运行。

别的应用遇到同样的情况，先看它的 App Store 版，或者开发者发布页上文件名带 `arm64`、`universal` 的下载。

### 能运行 Docker、虚拟机和安卓模拟器吗

Docker 和 ARM64 的 Linux 虚拟机可以，运行虚拟机的 `krunkit` 随系统安装，步骤见[虚拟机和 Docker](../userland/virt/README.md)。

用 Apple 虚拟化接口（Hypervisor、Virtualization）的应用不行，例如 MuMu 等安卓模拟器和 Parallels Desktop。

### 能用 GPU 跑 PyTorch 和大模型吗

能。用 `pip` 安装的 PyTorch（设备选 `mps`）、MLX，以及 llama.cpp 的 Metal 版本都不用改，直接就能用这块 GPU 训练和运行模型。后台在计算时，桌面和别的应用照样流畅。

模型要放得进 GPU 能用的内存，16 GB 的平板约 8.2 GiB。很小的模型用 CPU 可能更快：Qwen3 0.6B（4 位量化）用 MLX 在 GPU 上每秒约 75 个词；用 llama.cpp，CPU 四线程每秒约 150 个词，GPU 约 33 个。

### 能用时间机器备份吗

能。备份到局域网里的 SMB 共享（Mac 或 NAS），或者接在 USB-C 口的硬盘。依赖它之前，先用不重要的数据备份、恢复一次。

和 Apple 芯片的 Mac 一样，时间机器不恢复系统本身：系统用本项目的安装器重装，账户、应用和文件再用“迁移助理”从备份里取回。“更新”会保留 macOS 的用户数据，“重装 macOS”和“全新安装”会清空，之前先备份。

### 用“迁移助理”或时间机器恢复后，每次开机都要求重启

停在“重新启动”那一页时，先等几分钟，让系统把数据搬到位，再接上键盘按 Command-Q 退出这一页，进入桌面；页面有倒计时的，在它结束之前按。

进入桌面后逐项核对数据，**核对完之前不要清空原来的 Mac 或备份**：有人这样退出后，数据并没有搬过来。数据不全，或者下一次开机又出现这一页的，在“终端”里运行下面这条命令，把输出附在 Issue 里；有 `Shove failed` 的，说明数据没有搬成功。

```sh
grep -E 'SMShoveStep|systemmigrationd' /var/log/install.log | tail -n 200
```

也可以不用迁移助理：先把平板正常设置好，再从另一台 Mac 或移动硬盘拷贝文件。

## 键盘和手写笔

### 屏幕键盘什么时候出来，怎么收起

手指点在能打字的地方，屏幕键盘就升起，打字的地方没了它自己收起。菜单栏的键盘图标随时可以打开或收起它。

- **点了没有升起**：用鼠标点，或者应用自己把光标放进文本框时，它不出来，用手指点一下那个文本框。
- **接着键盘**：盖上键盘盖，或在外接键盘上打了字，它就收起，之后点文本框也不升起。这时想用它，点一下菜单栏的键盘图标，之后点文本框就会升起，直到再用实体键盘打字。
- **不想让它自己升起**：在菜单栏 ErhaiStatus 的面板里关掉“自动弹键盘”，只用图标打开。
- **锁屏和登录页**：它一直在屏幕顶部；接着或连着键盘时先收起，手指点一下屏幕就升起。没有出现或按不动时，同时短按电源键和旁边的音量键，换成系统自带的辅助功能键盘，再按一次换回来。
- **分成两半**：横屏时长按右下角的收起键，再长按一次合回整条。
- **当触控板用**：按钮太小点不准时，点空格左边的指针键，键盘就变成触控板：一指移动指针，轻点是左键；两指滚动，轻点是右键；下面两块是左键和右键，按住左键、另一指滑动就是拖动。点键盘图标变回键盘。

### 手写笔写不出来怎么办

先把笔吸附到平板上，再取下，让它连上平板。手写笔要经蓝牙收到平板的指令，才向屏幕发信号，登录后运行的应用 ErhaiPen 负责这一步：

1. 第一次使用时，把笔吸附到平板上，再取下。不能吸附的笔放在平板旁边，在“应用程序”里打开一次 ErhaiPen。
2. 以后取下笔就能写。笔吸附在平板上时，屏幕不扫描手写笔。
3. 换一支笔，重复第 1 步。

还是写不出来时，在终端运行 `erhai-pen status`，不用 `sudo`。它列出从蓝牙连接到屏幕收到笔信号的每一步，提交 issue 时请附上全部输出。常见的几种：

- `bluetooth  off`：在“系统设置 → 蓝牙”里打开蓝牙。
- `no command service`：笔可能在另一个系统里重新配对过。在“系统设置 → 蓝牙”里忽略这支笔，再吸附一次并取下。
- `firmware none` 且 `scan type 0`：没有读到笔的型号。用 `erhai-pen on 3` 指定类型，数字从 1 到 6，不确定时逐个试；设定会保留到下次开机之后。`erhai-pen on` 恢复自动选择，`erhai-pen off` 关闭手写笔。

### 原装键盘盖怎么复制粘贴

按 **左 Alt+C** 复制，按 **左 Alt+V** 粘贴。键盘盖按 Mac 的位置排列修饰键：空格两侧是 Command（⌘），外侧是 Option（⌥）。所以空格左边的 `Alt` 是 Command，再往左的 `Win` 是 Option，左 `Ctrl` 仍是 Control。

### 键盘盖取下后怎么继续用

登录后吸附键盘盖，几秒后系统会显示“连接请求来自：OnePlus Pad 2 Pro Keyboard”，点“连接”。以后取下来就能经蓝牙打字、用触控板，吸回去自动换回触点。

没有看到提示，或者点了“取消”，把键盘盖取下再吸附一次。不想再用，在“系统设置 › 蓝牙”里忽略这个设备。

### 没有键盘怎么截图

在桌面上同时短按电源键和旁边的音量键，截取全屏，等于按 ⇧⌘3。

## 充电、温度和外接显示器

### 充电功率为什么上不去，能由充电器直接供电吗

功率由充电器、电量和电池温度一起决定，电量越高、电池过冷或过热，功率越低。看最高功率要在电量 30% 以下、平板不烫时插上。

- **原装 SUPERVOOC** 最高 80 W，**支持 PPS 的 USB PD** 最高 10.5 V、5 A。
- **不支持 PPS 的 USB PD** 只用 9 V 这一档，最多 3 A，充电器标着 65 W、100 W 也一样：这台平板的充电电路用不了 12 V 和更高的固定档。经扩展坞充电时，扩展坞往往只转出固定档。
- **电脑的 USB 口**供电不足，接着时电量仍会下降。

能由充电器直接供电：接原装 SUPERVOOC 充电器，在状态栏面板里打开“直供电”，电池停在当前电量，不充不放，拔下充电器后自动关闭。要固定停在某个电量，就在“系统设置 → 电池”里把充电上限设到 100% 以下，电量到上限后同样由充电器直接供电。在“终端”里运行 `ioreg -rc ErhaiPower -w0 | grep -o '"BypassMode"=[A-Za-z]*'`，显示 `Yes` 就是正在直接供电；电量比停住的电量或上限高出 1%，或者电池偏热时，会暂时显示 `No`。

仍然觉得不对的，按[怎么取日志](#怎么取日志)里“充电慢或充不进”一条取日志。

### CPU 到 100 °C 正常吗

正常。状态栏显示的是芯片内部最热一点的温度，满载时明显高于外壳。CPU 到 118 °C、GPU 到 105 °C 才降频，到 125 °C 关机保护，和同一台平板上的 Linux 一致；亮屏、打开应用时冲高几秒也正常。状态栏面板的温度卡片分别显示处理器、显卡、机身和电池的温度。

没有操作却一直很高时，打开“活动监视器”，按 CPU 排序，看是哪个程序。云盘同步、给新接的硬盘建搜索索引都会这样，做完自己停下。

想让平板凉一些，打开“系统设置 → 电池”里的低电量模式：满载时最热的核心从 104 °C 降到 56 °C，性能约降三分之一。

### 接上显示器没有画面，或者没有 4K 120 Hz

没有画面时先换线：很多充电线只能充电，不传画面，用显示器自带的线，或标着能传视频的线。USB-C 直连仍然没有画面的，改接扩展坞的 HDMI 或 DisplayPort 口。

- 最高 5K 60 Hz、4K 120 Hz、1440p 144 Hz，没有 4K 240 Hz。4K 120 Hz 要显示器支持显示流压缩（DSC），有的显示器要在自己的菜单里打开；第一次接上时是 60 Hz，在“系统设置 → 显示器”里选 120 Hz。
- 扩展坞同时传 USB 3 数据时，留给画面的带宽少一半，4K 的刷新率可能更低。
- 同时只能接一台显示器。

换了线和接口还是没有画面的，按[怎么取日志](#怎么取日志)里“外接显示器没有画面”一条取日志。

## 限制、设置和日志

### 哪些不能用，有哪些限制

不能用：

- FileVault 磁盘加密，以及依赖 Apple 安全芯片的 iCloud 高级数据保护；
- 在“系统设置”里更新 macOS，见[上文](#能更新-macos或者自己选-macos-版本吗)；
- [Intel 应用](#装不了-rosettaintel-应用能运行吗)、[App Store 里为 iPhone 和 iPad 设计的应用](#为什么-iphone-和-ipad-应用下载了打不开)、[安卓模拟器和 Parallels Desktop](#能运行-docker虚拟机和安卓模拟器吗)；
- [“接力”、通用剪贴板、iMessage 和“家庭”](#登录了-apple-账户隔空投送和接力能用吗)；
- 指纹和人脸解锁：平板没有触控 ID；前置相机只拍平面图像，没有测深度的硬件，用照片就可能骗过去；
- 第三方内核扩展，例如 Tuxera NTFS、部分虚拟网卡和安全软件：它们要在 Mac 的恢复模式里降低安全级别才能装，这台平板的启动方式没有这一步。请改用不装内核扩展的方案。

已知限制：

- 睡眠时系统不在后台更新数据（Mac 上的“电能小憩”）：平板只在你按电源键、打开键盘盖、按键盘盖上的键、插上充电器，或到了应用、`pmset` 预约的时间时醒来。双击屏幕不会点亮。
- 平板只有一个 USB-C 口，要同时接显示器、外设和充电，需要带供电的扩展坞。
- 用平板上的“屏幕共享”连接别的 Mac 时请选“标准”：“高性能”用 4:4:4 的视频，这块芯片只能解码 4:2:0，画面是黑的。
- MetalFX 的帧插值还不能用，请勿在游戏里打开；超分辨率可以用。
- 应用不能创建每次使用都要确认密码或生物识别的 `SecureEnclave` 密钥，创建时会报错；不带这类条件的可以创建，由软件保护，见[安全说明](../SECURITY.md)。

### 装完和原生 macOS 有哪些设置不同

只改了不得不改的：

| 设置 | 这里 | 原因 |
| --- | --- | --- |
| 开机设置向导、键盘设置助理 | 跳过 | 装完开机就能直接用 |
| 界面语言、输入法 | 安装时选的语言（默认简体中文）；选简体中文时另开简体拼音（默认仍是 ABC） | 跳过了设置助理，语言改在安装时选（电脑路线由 recipe 的 `language` 决定，见[构建说明](BUILD.md#自定义账户与文件)）；选其他语言时不另加输入法。都可在“系统设置 → 通用 → 语言与地区”和“键盘 → 输入法”里改 |
| 自动登录安装时设置的账户，管理员 | 开 | 同上 |
| Wi‑Fi 监管国家码 | 中国（CN） | 由安装时选的语言与地区决定（电脑路线由 recipe 的 `locale` 决定，见[构建说明](BUILD.md#自定义账户与文件)），装好后在系统设置里改地区不影响它。在别的国家使用时，安装时选对应的地区 |
| 账户的 SecureToken | 纯软件实现 | 默认账户与在“用户与群组”里新建的账户均使用纯软件的 SecureToken（无安全芯片保护，见 [SECURITY](../SECURITY.md)），以便“查找我的 Mac”等 LocalAuthentication 策略校验本机密码 |
| 锁屏延时 | 多了一项系统配置 | 没有安全芯片时系统会一熄屏就锁屏；有了这一项，锁屏按原生的延时 |
| 隔空投送的配对码 | 关闭 | 用配对码时，同一个 Apple 账户的设备互相看不到，见[上文](#登录了-apple-账户隔空投送和接力能用吗) |
| Apple Music 的 HLS 串流（`noHLS`） | 关闭 | “音乐”默认用的 HLS 串流需要 Apple 的安全芯片，在平板上播放不了；关闭后，歌曲改用 Apple 的 256 kbps AAC 文件，仍由系统校验订阅。只通过 HLS 提供的无损和杜比全景声不能用 |
| 蓝牙 GATT MTU | 512（原生 527） | 官方键盘取下后走蓝牙时，它的 HID 报告描述符有 567 字节，超过 ATT 属性 512 字节的上限；MTU 为 517 时系统只读到前 516 字节，键盘和触控板都用不了。每次开机检查一遍 |
| 后台服务：watchdogd、mobileactivationd、prngseedd，下载 Apple 智能模型的 modelcatalogd 和 ModelCatalogAgent，以及提示 macOS 更新的 SoftwareUpdateNotificationManager | 关闭 | 前三个在这台平板上跑起来有害：反复重启、让调用它们的程序一直等待，或者退出时让内核出错。macOS 把所有不是虚拟机的 Mac 都算作支持 Apple 智能，会给这里没有的神经网络引擎下载几 GB 的模型，所以不下载模型，Apple 智能的功能显示为模型不可用；Spotlight 和 Siri 照常可用。macOS 的更新在这里装不了，所以不提示。触控 ID、NFC、蜂窝等服务照常运行，自己发现没有硬件，和没有这些硬件的 Mac 一样。清单和每项的原因见 `image/disabled-jobs`。升级时也会在开机时关闭；新版本不再关闭的服务，升级后开机时重新打开 |

新账户的默认壁纸是系统自带的静态壁纸 Mac Blue：动态壁纸常驻约 164 MB 内存，其中约 100 MB 是显存。动态壁纸都还在，可以在系统设置里换回。屏幕保护程序、唤醒时要不要密码和 Spotlight 都和原生一样。安全方面的不同见[安全说明](../SECURITY.md)。

### 怎么取日志

一个 Issue 只写一件事，写清四样：

- 型号、内存和存储，装了哪些系统，当时接着什么充电器、扩展坞或外设；
- 项目的版本号，见[怎么看版本](#怎么看版本)；
- 怎么做会出现，是每次都出现还是偶尔，从哪个版本开始；
- 问题报告，以及下面和问题对应的日志。

**问题报告**：1.3.0 起，问题出现后一小时内点状态栏图标，在“更多”菜单里选“收集问题报告”，最长两分钟后会打开一个文本文件，看过再附上，文件留在桌面上。它包括版本、上一次是怎么结束的、最近一次充电的记录、驱动最近一小时的日志，以及窗口服务器、图形驱动和本项目的程序最近一天的崩溃记录；用户名、电脑名、序列号和硬件地址已经涂掉，不包含其他程序的日志，也不会自动发送。

问题不在这些范围里，或者进不了桌面时，按下面的方法单独取：

- **系统日志**：问题出现后尽快运行 `log show --last 10m --style compact > ~/Desktop/system-log.txt`，附上这个文件。
- **应用崩溃**：崩溃报告在 `/Library/Logs/DiagnosticReports` 和 `~/Library/Logs/DiagnosticReports`。
- **内核日志**：`sudo dmesg > ~/Desktop/kernel-log.txt`。
- **平板自己重启或关机了**：再开机后尽快运行 `sudo sysctl -n machdep.sm8750_last_reset machdep.sm8750_last_panic > ~/Desktop/last-reset.txt` 和 `sudo sysctl -n machdep.sm8750_last_console > ~/Desktop/last-console.txt`，附上这两个文件：前者写明上一次是怎么结束的、电源芯片记下的最近三次复位，以及关机后由什么开机，后者是重启前的内核日志。
- **充电慢或充不进**：拔下充电器后、重启之前，运行 `ioreg -r -c ErhaiPower -d 1 | grep LastCharge > ~/Desktop/last-charge.txt`，附上这个文件，写明充电器的型号。它记着最近一次充电走的通路、最高功率、时长和充电器报告的档位。接着扩展坞充电中途停下时，再附上 `sudo dmesg | grep "ErhaiPower: port" > ~/Desktop/port.txt`：供电方向每次改变时，它记下改变之前发生了什么。
- **外接显示器没有画面**：接着显示器，运行 `sudo dmesg | grep -E "Sm8750Dp|ErhaiPower: port" > ~/Desktop/display.txt`，附上这个文件，写明显示器型号、用的线，以及直连还是经扩展坞。
- **桌面突然退回登录界面**：这是窗口服务器退出，不是重启。附上 `/Library/Logs/DiagnosticReports` 里时间对得上的 `WindowServer` 报告和这时段的系统日志。
- **安装或升级出错**：附上出错屏的“停在”和原因，以及 ESP 上的 `EFI/erhai-installer/install.log`（取法见[提 Issue](INSTALL.md#提-issue)）；电脑路线附上 `tools/install` 在终端里的完整输出。不要附上备份文件。

附上之前去掉序列号、Wi‑Fi 名称、账户等个人信息。安全问题不要公开提 Issue，见[安全说明](../SECURITY.md)。

### 怎么看版本

- 本项目的版本：在终端运行 `ioreg -p IODeviceTree -n chosen -r -l | grep firmware-version`，`system-firmware-version` 是项目版本和 12 位提交号，`firmware-version` 是 DarwinBoot 和 UEFI 的钉住提交。状态栏面板的标题栏上也有版本号。
- macOS 的版本：运行 `sw_vers`。
- `/Library/Application Support/onepluspad-2pro-macos/` 里的 `VERSION` 记着项目版本、提交号和 UTC 构建日期；同一目录还有项目和各组件的声明与许可。
