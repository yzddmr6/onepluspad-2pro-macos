<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 安装、升级与恢复

[English](INSTALL.en.md)

安装在平板上完成：电脑只运行一条 `fastboot boot installer.img`，之后在平板的触控界面上选布局、连 Wi‑Fi、确认，平板自己从 Apple 和本仓的 Release 下载文件、组装系统盘并写盘。本页按顺序讲：准备、安装、装好以后、升级、多系统、恢复，最后是出错时怎么办。

想在电脑上构建安装包、从电脑安装的开发者，见[构建](BUILD.md)。

> [!CAUTION]
> 全新安装会清空平板上 Android、Linux 和 macOS 的全部用户数据。安装器只备份分区表和启动分区，不备份你的文件。请先自己备份。

## 准备

### 平板

| 项目 | 要求 |
| --- | --- |
| 型号 | 一加平板 2 Pro，型号 OPD2413。刷了海外版 OxygenOS、项目号变为 24976 的同一台平板也可以。OPPO Pad 4 Pro（OPD2409）和 OnePlus Pad 3（OPD2415）由社区适配，维护者没有实机验证。安装器从分区表认出型号，不用另外选 |
| 内存与存储 | 12 GB 或 16 GB 内存，256 GB 或 512 GB 存储。8 GB 内存的版本不支持 |
| Bootloader | 已解锁 |
| 活动槽 | A。`fastboot getvar current-slot` 显示 `a` |
| 原厂系统 | 开发和测试用 ColorOS 16 `OPD2413_11.C.34_1340_202607031844`，随仓的原厂固件也取自这个更新包；在 ColorOS 15（`A.25`）上也装成过。不要升级到 ColorOS 17，原因见[不要接收 Android 的系统更新](#不要接收-android-的系统更新) |
| 电量 | 不低于 30%，或接着充电器。电量低于 30% 又没接充电器时，安装器不开始写盘 |

不需要先装 Ubuntu。解锁 Bootloader 本身会清空平板，请在解锁之前备份；本项目不讲解锁方法。已经升级到 ColorOS 17 的平板，先确认还能进入 bootloader fastboot（见[进入 fastboot](#进入-fastboot)）。

活动槽是 B 时（接收过系统更新的平板常见），不要用 `fastboot --set-active=a` 切换：它不交换 vbmeta 分区的类型，安装器会拒绝，A 槽里也还是旧版 Android。请在 B 槽的原厂系统里，从“设置 → 软件更新 → 本地安装”安装同一版本的完整系统包，系统会写入 A 槽并从 A 槽重启。确认 `current-slot` 为 `a` 后再开始。

### 电脑、网络和充电器

| 项目 | 要求 |
| --- | --- |
| 电脑 | Windows、macOS 或 Linux 都可以，只用来运行一次 `fastboot boot` |
| 程序 | Google 的 [Android SDK Platform-Tools](https://developer.android.com/tools/releases/platform-tools)，其中的 `fastboot` |
| 连接 | 一根 USB-C 数据线 |
| 网络 | 一个能上网的 Wi‑Fi（开放、WPA2 或 WPA3 个人网络）。平板从 GitHub（`github.com`、`objects.githubusercontent.com`）下载本版的预构建包和 `installer.img`，约 120 MiB；从 Apple（`updates.cdn-apple.com`）下载系统文件，约 13 GiB。Wi‑Fi 屏上会写明这次要下载多少。访问不了 GitHub 的网络，见[平板连不上 GitHub 或下载很慢](FAQ.md#平板连不上-github-或下载很慢怎么办) |
| 充电器 | 安装过程中一直接着 |

### 进入 fastboot

安装和恢复都从 bootloader fastboot 开始，不能用 fastbootd。进入方法：

- 平板在 Android 里：打开 USB 调试后在电脑上运行 `adb reboot bootloader`，或者用解锁 Bootloader 时进入 fastboot 的方法；
- 平板在 Ubuntu 里：运行 `sudo reboot bootloader`；
- 已装本项目的 macOS：开机时按住音量键打开启动菜单，选 `Fastboot`；
- 任何状态下（包括开机循环、没有反应）：同时按住电源键和音量下键约 10 秒，屏幕出现 fastboot 界面后松开。

连上电脑后核对（`fastboot getvar` 的结果打印在标准错误上）：

```sh
fastboot devices
fastboot -s SERIAL getvar is-userspace 2>&1
fastboot -s SERIAL getvar current-slot 2>&1
fastboot -s SERIAL getvar unlocked 2>&1
```

`SERIAL` 是 `fastboot devices` 第一列的序列号，下文的命令都把它换成你的序列号。三项应分别是 `is-userspace: no`（bootloader fastboot）、`current-slot: a`、`unlocked: yes`。显示 `is-userspace: yes` 时平板在 fastbootd，运行 `fastboot -s SERIAL reboot bootloader`。

## 安装

### 启动安装环境

从本仓[最新 Release](https://github.com/yzddmr6/onepluspad-2pro-macos/releases/latest) 下载附件 `installer.img`，平板停在 fastboot、连上电脑后运行：

```sh
fastboot -s SERIAL boot installer.img
```

这条命令只把安装环境临时启动到内存里，不写平板。几秒后平板显示安装界面，之后可以拔掉数据线，接上充电器。电脑的事到这里就做完了。

`installer.img` 只装它所在 Release 的版本：它带着这一版其余预构建包的 SHA-256 清单，下载后逐个核对。

### 在平板上安装

界面是触控的，欢迎屏上的“English”或“中文”按钮切换界面语言。依次是：

1. **欢迎**：右边列出这台平板的型号、内存与存储、现有系统、电量和 Bootloader 状态，左边是“项目版本”。平板上还没装过本项目时，点“开始”；装过时，这里是几张选项卡，见[装好以后](#装好以后)。
2. **选择布局**：四种布局各一张卡片，条上按比例画出各系统的大小，见下面的[布局](#布局)。下面一行是“语言与地区”：简体中文 · 中国大陆、繁體中文 · 台灣、English · US、English · UK、日本語 · 日本、한국어 · 대한민국。它决定装好的系统的语言、区域和时区，也决定 Wi‑Fi 按哪个国家的规定工作。选好后点“继续”。
3. **连接 Wi‑Fi**：左边是扫描到的网络，选一个，用屏幕键盘输入密码，点“连接”。连不上时显示“密码不对，请重新输入。”、“已连上，但没有拿到网络地址。”或“连接超时。”。
4. **确认安装**：琥珀色的“将清空”列出要清空的内容，“保留”列出不动的内容，下面是各系统分到的大小和“预计约 N 分钟”；含 Linux 的布局另有一行，写明 Ubuntu 只预留分区，之后用一加 Linux 项目安装。看清楚后**按住“按住 2 秒开始”两秒**，安装才开始；点“返回”可以回去改。
5. **安装中**：左边是百分比、剩余时间和进度条，右边是各步骤：检查设备、分区、下载（带已下载、总量和速度）、组装系统盘、写入启动。安装期间请一直接着充电器，不要关机。
6. **安装完成**：点“重启进入 macOS”，或等 10 秒自动重启。含 Linux 的布局在这里再提示一次 Ubuntu 之后用一加 Linux 项目安装。

全新安装或重装 macOS 时，在选择地区后设置管理员用户名和密码，也可选择公开的默认账户 `erhai` / `yzddmr6`。两者都会自动登录，系统会以可逆形式保存登录密码，请勿复用其他服务的密码。在“确认安装”之前什么都没写；停在某一屏 15 分钟不操作，平板会正常重启，回到原来的系统。

### 布局

安装器默认把 Android 的 `userdata` 缩到 16 GiB；含 Linux 的布局把剩下的空间在 Linux 和 macOS 之间对半分。

| 布局 | 装的系统 | 512 GB 机型 | 256 GB 机型 |
| --- | --- | --- | --- |
| macOS | 只有 macOS（`userdata` 留 16 GiB 占位） | macOS 约 443 GiB | macOS 约 201 GiB |
| Android + macOS | 原厂 Android 和 macOS | Android 16 GiB，macOS 约 443 GiB | Android 16 GiB，macOS 约 201 GiB |
| Ubuntu + macOS | macOS，为 Ubuntu 预留分区 | Linux 系统 60 GiB、数据约 162 GiB，macOS 约 221 GiB | Linux 系统 60 GiB、数据约 41 GiB，macOS 约 100 GiB |
| Android + Ubuntu + macOS | 原厂 Android 和 macOS，为 Ubuntu 预留分区 | Android 16 GiB，Linux 同上一行，macOS 约 221 GiB | Android 16 GiB，Linux 同上一行，macOS 约 100 GiB |

macOS 一栏是系统盘的大小；另有 1 GiB 的 `macos_esp` 和 8 MiB 的 `macos_nvram`。含 Ubuntu 的布局只留出 Ubuntu 的分区，见[含 Linux 的布局：Ubuntu](#含-linux-的布局ubuntu)。自定分区大小只在电脑路线上提供，见[构建](BUILD.md#自定义账户与文件)。

### 会写哪些分区

| 分区 | 全新安装时 |
| --- | --- |
| 分区表 | `userdata` 之后的空间重新划分：含 Linux 时建 `linux_rootfs`（60 GiB）和 `linux_data`；然后是 `macos_esp`（1 GiB）、`macos_nvram`（8 MiB）和 `macos` |
| `userdata`、`metadata` | 擦除。`userdata` 缩到 16 GiB |
| `macos_esp` | 格式化为 FAT32，写入启动文件、本机身份、传感器校准包、安装环境和安装器的备份（见[恢复](#恢复)） |
| `macos_nvram` | 清零 |
| `macos` | 在分区上直接组装系统盘 |
| `linux_rootfs`、`linux_data` | 含 Linux 的布局：只建分区，不写内容 |
| `boot_a` | 最后写入，写完整分区读回核对 |
| `init_boot_a`、`vendor_boot_a` | 不写。含 Android 的布局要求它们是原厂内容，否则拒绝安装 |
| 原厂引导程序和固件（xbl、abl、tz、hyp、aop、devcfg、uefi）、Android 系统分区、B 槽、vbmeta、persist 和校准分区、dtbo、recovery、misc | 不写 |

写盘之前，安装器把分区表和 A 槽的 `boot_a`、`init_boot_a`、`vendor_boot_a` 备份到 ESP 的 `EFI/erhai-installer/backup/`，“恢复 Android”用它。以后再安装时保留第一次的备份。

### 中途断电或复位

`boot_a` 是最后一步才写的。在那之前断电、复位或强制重启，平板会启动 `boot_a` 里原来的系统，它可能起不来；安装做到哪一步记在 ESP 的 `EFI/erhai-installer/state.json` 里。这时：

1. [进入 fastboot](#进入-fastboot)，再运行一次 `fastboot -s SERIAL boot installer.img`；
2. 欢迎屏的第一项就是中断的那个操作，选它，再走一遍后面的屏，按住开始；
3. 安装器核对分区表和上次计划的一致后，从中断的地方接着做，已经做完的步骤不重做。

如果欢迎屏没有出现中断的操作（刚改完分区表、ESP 还没建好时中断），选原来的操作重新开始。

## 装好以后

- **开机**：只装 macOS 的布局直接进 macOS；多系统布局显示启动菜单，5 秒后进 macOS。
- **账户**：使用默认账户请立即用 `passwd` 改密。删除旧账户前，先验证新管理员能登录并备份主目录。自动登录、辅助键盘和输入法可能需要重新配置。
- **核对版本**：在“终端”里运行 `sw_vers`，`ProductVersion` 应为 `27.3`，`BuildVersion` 应为 `26C62`；运行 `ioreg -p IODeviceTree -n chosen -r -l | grep system-firmware-version`，显示本项目的版本号和 12 位提交号。
- **安装与更新**：启动菜单里多了一项“安装与更新”。它从 ESP 启动同一个安装环境，不用电脑。欢迎屏上有这几项（只列出这台平板能用的）：

| 选项 | 做什么 |
| --- | --- |
| 更新到 N | 数据全部保留，只换启动文件和内核。见[升级](#升级) |
| 重装 macOS | 清空 macOS，Android 和 Ubuntu 不动。见[只重装 macOS](#只重装-macos) |
| 全新安装 | 重新选择布局，按布局清空 |
| 恢复 Android | 移除 macOS，回到原厂 Android 布局。见[恢复 Android](#恢复-android) |

`fastboot boot installer.img` 启动的安装环境也是同样的选项。

## 升级

### 在平板上更新

macOS 版本不变的新版本，在平板上更新：在电脑上对新版本的 `installer.img` 运行 `fastboot boot`，选“更新到 N”，连 Wi‑Fi，按住开始。开机菜单里的“安装与更新”启动的是已装版本的安装环境，用来重装 macOS、恢复 Android 或接着做中断的操作，不能升到新版本。

更新只下载内核集合要用的那一个 Apple 文件和本版的预构建包，在内存里重新生成启动载荷：

| 内容 | 更新时 |
| --- | --- |
| ESP 上的 `BOOT.BIN`、`UniXNU.efi` | 旧的先留作 `BOOT.PREV.BIN`、`UniXNU.prev.efi`，再写入新的 |
| ESP 上的 `VERSION`、`Ext4Dxe.efi`、安装环境 | 换成新的 |
| `boot_a` | 与新版本相同时不动；不同时写入新的并读回核对，失败时恢复原来的 `boot_a` 和 ESP 文件 |
| 菜单配置、本机身份、传感器校准包 | 保留 |
| macOS 的系统盘（你的文件和设置）、Android、Ubuntu、分区表 | 不动 |

项目自己的组件（图形驱动、Wi‑Fi 和蓝牙服务、相机应用、命令行工具、外设固件）都在 `BOOT.BIN` 里，所以更新会一起换掉它们，见[架构](ARCHITECTURE.md#项目映像)。新版本连续启动失败时，启动固件自动改用上一版的 `BOOT.PREV.BIN`。

平板上的“更新”要用到安装器存在 ESP 上的系统扫描结果（`EFI/DARWIN/scan/`），只有用本页的平板安装器装的系统才有。

### 从 0.13.x 升级

0.13.x 是从电脑安装的，ESP 上没有平板更新要用的扫描结果，请用电脑上的 `tools/install update` 升级，保留数据，见[构建：从电脑升级](BUILD.md#从电脑升级)。也可以在平板上选“重装 macOS”，会清空 macOS 上的数据。

### 只重装 macOS

“重装 macOS”保留 Android 和 Ubuntu 连同数据，按已装的布局重写 macOS 的系统盘、ESP 上的启动文件和 NVRAM，**macOS 上的文件和设置都会清空**。分区表不改；ESP 上的本机身份、菜单配置和 `EFI/erhai-installer/` 保留。布局屏只给出已装的布局，可以重新选语言与地区。

### 换 macOS 版本

带来另一个 macOS 版本的新版本，平板上的“更新”不能用：它不换系统盘，遇到系统不同时停下并提示改用安装包。要换系统并保留数据，用电脑路线的 `tools/install update`，见[构建：从电脑升级](BUILD.md#从电脑升级)；不需要保留 macOS 的数据时，在平板上选“重装 macOS”。

## 多系统

### 启动菜单

多系统布局开机显示 UniXNU 启动菜单，倒计时 5 秒后进默认系统（装好时是 macOS）。音量键上下移动，电源键确认；菜单里还有“安装与更新”、`Restart`、`Power off` 和 `Fastboot`。只装 macOS 的布局开机直接进 macOS，开机时按住音量键可以打开菜单。

在 Ubuntu 里可以用 `boot-switch list` 查看、用 `sudo boot-switch default macos|linux|android` 修改默认系统。倒计时是 ESP 上 `EFI/UniXNU/unixnu.toml` 里 `[boot]` 段的 `timeout`（秒，0 为不停留），要改就在 Ubuntu 里挂载 `/dev/disk/by-partlabel/macos_esp` 后编辑；更新会保留这个文件。macOS 看不到这个分区，所以没有 Ubuntu 的布局装好后不能改默认系统和倒计时，只能每次开机在菜单里选，或用下面的 `boot-switch next`。

### 在系统里切换

在 macOS 或 Ubuntu 里运行：

```sh
sudo boot-switch next linux
```

把 `linux` 换成 `macos`、`android` 或 `menu`（停在菜单）。这条命令在 PMIC 里记下一次性的启动请求后立即重启，加 `--no-reboot` 则等你自己重启。它不写 `boot_a`。macOS 的状态栏面板里也有重启到 Ubuntu 或 Android 的按钮。

### 含 Linux 的布局：Ubuntu

含 Ubuntu 的布局，安装器只按布局建好 `linux_rootfs`（60 GiB）和 `linux_data`，不往里写内容。Ubuntu 之后用[一加平板 2 Pro 的 Ubuntu 项目](https://github.com/yzddmr6/onepluspad-2pro-mainline)安装进这两个分区；在电脑上手工装入的做法见[构建：装入 Ubuntu](BUILD.md#含-linux-的布局装入-ubuntu)。装入时不要写 `boot_a`，那里是本项目的启动程序。

`linux_rootfs` 的 `/boot/erhai/` 里有内核、initrd、设备树和命令行时，启动菜单才列出 Ubuntu。分区还空着时菜单里没有这一项，自动启动和启动失败后的回退也不会选它。重装 macOS 不动这两个分区。

### 不要接收 Android 的系统更新

含 Android 的布局装好后，不要在原厂 Android 里安装 ColorOS 更新。虚拟 A/B 更新会把新系统写进 A 槽的动态分区，菜单里的 Android 随之无法启动；之后的更新还可能改写 `boot_a`，启动菜单会消失。

也不要升级到 ColorOS 17。社区反馈它的 bootloader 进不了 fastboot，而本项目的安装和恢复都从 fastboot 开始；还没解锁 Bootloader 时升级上去，就再也无法解锁。

## 恢复

原厂引导程序不会被改动，平板总能[进入 fastboot](#进入-fastboot)，总能再运行一次 `fastboot boot installer.img`。

### 平板开不了机

- **macOS 连续两次起不来**：启动固件先改用上一版的 `BOOT.PREV.BIN`；仍然失败时停在启动菜单，提示 `macOS failed twice in a row; Install and update selected`，选中“安装与更新”，空闲一会儿后自动启动它。在安装环境里可以选“重装 macOS”或“恢复 Android”，也可以在菜单里选别的系统。
- **进不了菜单**：长按电源键强制重启，[进入 fastboot](#进入-fastboot)，运行 `fastboot -s SERIAL boot installer.img`，在欢迎屏选要做的操作。
- **安装或更新中途停下**：见[中途断电或复位](#中途断电或复位)。

**不要自己擦除 `boot_a`**：这台平板的 ABL 在 `boot_a` 没有 AVB 尾部时拒绝 `fastboot boot`（`Load Error`），安装环境就启动不了。

### 恢复 Android

在安装环境的欢迎屏选“恢复 Android”，确认屏写着“将清空：这台平板上的全部数据”，按住开始。不需要 Wi‑Fi。安装器核对 ESP 上的备份属于这台平板和这块磁盘，先刷回原厂的 `init_boot_a`、`vendor_boot_a`、`boot_a`，再还原安装前的分区表，擦除 `userdata` 和 `metadata`，然后重启进入 Android，重新走一遍 Android 的开机设置。已擦掉的 Android 文件和之前的 Linux、macOS 都找不回来。Bootloader 保持解锁。

只有 ESP 上有安装器备份时才有这一项。用电脑安装的平板，备份在电脑的 `--work` 目录里，用 `tools/install restore-android` 恢复，见[构建：恢复 Android](BUILD.md#从电脑恢复-android)。

## 出错时

### 出错屏

安装器出错就停下，显示“安装没有完成”：

- **停在**：出错的那一步（检查设备、分区、下载、组装系统盘或写入启动）；
- 一行原因，例如电量不够时的 `Battery at 20% and not charging: connect a charger (at least 30% without one)`，下载失败时的 `HTTP 404 …`；
- 去哪里提 Issue，ESP 已经建好时还写明日志文件 `EFI/erhai-installer/install.log`；
- “重试”回到确认屏，再按住开始就从停下的地方接着做（需要联网而网络断了时回到 Wi‑Fi 屏）；“关机”关掉平板。

网络和电量这类原因，处理后点“重试”即可。“检查设备”一步报 `Only active slot A is supported`、`Unlock the tablet before installation` 时，按[平板](#平板)的要求处理；报分区表认不出来时，什么都没写，不要自己改分区表，提 Issue。

### 提 Issue

在 [GitHub Issues](https://github.com/yzddmr6/onepluspad-2pro-macos/issues) 提 Issue，写上出错屏的“停在”和原因（拍下出错屏最方便），并附上日志 `EFI/erhai-installer/install.log`。它在 `macos_esp` 分区里，每一步开始、出错和完成时都会更新。含 Ubuntu 的布局可以在 Ubuntu 里读到：

```sh
sudo mount -o ro /dev/disk/by-partlabel/macos_esp /mnt
cp /mnt/EFI/erhai-installer/install.log ~/
sudo umount /mnt
```

出错屏没有写日志文件时，ESP 还没建好，只能把屏幕上的原因写进 Issue。更多日志的取法见[怎么取日志](FAQ.md#怎么取日志)。
