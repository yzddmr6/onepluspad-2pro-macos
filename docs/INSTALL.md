<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 安装、升级与恢复

[English](INSTALL.en.md)

本页按顺序讲：准备、取得源码、构建安装包、安装、装好以后、升级、多系统、恢复，最后是工具打印的出错信息和处理办法。让 AI 助手代为操作时，请它读 [AI 助手安装流程](AGENT-INSTALL.md)。

> [!CAUTION]
> 全新安装会清空平板上 Android、Linux 和 macOS 的全部用户数据。安装器只备份分区表和启动分区，不备份你的文件。请先自己备份。

## 准备

### 平板

| 项目 | 要求 |
| --- | --- |
| 型号 | 一加平板 2 Pro，型号 OPD2413。刷了海外版 OxygenOS、项目号变为 24976 的同一台平板也可以 |
| 内存与存储 | 12 GB 或 16 GB 内存，256 GB 或 512 GB 存储。8 GB 内存的版本不支持 |
| Bootloader | 已解锁 |
| 活动槽 | A。`fastboot getvar current-slot` 显示 `a` |
| 原厂系统 | 开发和测试用 ColorOS 16 `OPD2413_11.C.34_1340_202607031844`，随仓的原厂固件也取自这个更新包；在 ColorOS 15（`A.25`）上也装成过。不要升级到 ColorOS 17，原因见[不要接收 Android 的系统更新](#不要接收-android-的系统更新) |

不需要先装 Ubuntu。解锁 Bootloader 本身会清空平板，请在解锁之前备份；本项目不讲解锁方法。已经升级到 ColorOS 17 的平板，先确认还能进入 bootloader fastboot（见[进入 fastboot](#进入-fastboot)）。开始前把平板充满电。

活动槽是 B 时（接收过系统更新的平板常见），不要用 `fastboot --set-active=a` 切换：它不交换 vbmeta 分区的类型，安装器会拒绝，A 槽里也还是旧版 Android。请在 B 槽的原厂系统里，从“设置 → 软件更新 → 本地安装”安装同一版本的完整系统包，系统会写入 A 槽并从 A 槽重启。确认 `current-slot` 为 `a` 后再开始。

### 构建用的电脑

安装包要在本地构建，见[为什么要自己构建](FAQ.md#为什么要自己构建不提供下载)。下面是推荐的预构建模式（`--prebuilt auto`）的要求；完整源码构建另需 Docker、Xcode SDK 和 KDK，见[构建说明](BUILD.md)。

| 项目 | 要求 |
| --- | --- |
| 系统 | x86_64 Linux（含开启 KVM 的 Windows WSL2）。`/dev/kvm` 存在，当前用户能读写（在 `kvm` 组里） |
| Python | 3.12 或更新 |
| 程序 | Ubuntu 24.04 上运行 `sudo apt install git tar cpio dpkg zstd file busybox-static qemu-system-x86 mtools python3-cryptography liblzfse1`。构建开始前的检查会列出缺少的每一项 |
| 空间 | `--output` 所在的文件系统有 35 GiB 可用空间，并支持稀疏文件（ext4、XFS、Btrfs 都可以）。在同一个输出目录里再次构建需要约 25 GiB |
| 网络 | 首次构建从 Apple 的服务器下载约 13 GiB 的系统文件，从本仓的 GitHub Release 下载预构建包 |

预构建模式不需要 Docker、Xcode、KDK，也不需要 Apple 账号。

### 安装用的电脑

| 项目 | 要求 |
| --- | --- |
| 系统 | Linux、macOS 或 Windows。可以和构建用的电脑是同一台 |
| Python | 3.11 或更新 |
| 程序 | `fastboot`（Android platform-tools；Ubuntu 上运行 `sudo apt install fastboot adb`，Windows 上使用 Google Platform Tools 的 `fastboot.exe`） |
| 文件 | 与构建时相同版本的源码，以及构建出的安装包目录 |
| 连接 | 一根 USB-C 数据线 |

Linux 电脑先装一次 udev 规则（在源码目录里运行）。它让当前用户能打开安装环境的 USB 串口，并让 ModemManager 不去碰这个串口。没装或是旧版时，安装器在启动平板之前就会停下并给出这两条命令。macOS 和 Windows 电脑不需要这一步。

```sh
sudo install -m 644 tools/installer/70-onepluspad-2pro-macos-installer.rules /etc/udev/rules.d/
sudo udevadm control --reload
```

Windows 电脑直接运行 `python tools\install`，不需要 `usbipd` 透传 USB。平板进入 bootloader fastboot 后，若设备管理器里显示未装驱动的 `Android`（`VID_18D1&PID_D00D`），装一次官方 Google USB Driver 并为其选用 `Android Bootloader Interface`。RAM 安装环境的 USB 串口由系统自带的 `usbser.sys` 接管，不需要另装驱动；如果此前用 `usbipd` 绑定过平板，先在管理员终端运行 `usbipd unbind --all` 释放。在 WSL2 里构建安装包时，按[构建安装包](#构建安装包)直接在 WSL2 中运行 `tools/build`，构建完成后在 Windows 上运行 `python tools\install`，`--bundle` 指向 `\\wsl.localhost\<发行版>\...`，`--work` 放在 Windows 本地磁盘。

### 进入 fastboot

安装、升级和恢复都从 bootloader fastboot 开始，不能用 fastbootd。进入方法：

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

`SERIAL` 是 `fastboot devices` 第一列的序列号，下文所有命令都把它换成你的序列号。三项应分别是 `is-userspace: no`（bootloader fastboot）、`current-slot: a`、`unlocked: yes`。显示 `is-userspace: yes` 时平板在 fastbootd，运行 `fastboot -s SERIAL reboot bootloader`。

## 取得源码

```sh
mkdir -p ~/erhai-macos
cd ~/erhai-macos
git clone --branch main https://github.com/yzddmr6/onepluspad-2pro-macos.git
cd onepluspad-2pro-macos
cat VERSION
```

`main` 分支只在发布时更新，内容就是最新的 [Release](https://github.com/yzddmr6/onepluspad-2pro-macos/releases)，`cat VERSION` 显示的版本号应与 Release 页面最上面的版本相同。`dev` 是开发中的代码，和 Release 的预构建包对不上，不能用来安装。下载 Release 附带的源码压缩包解压后使用也可以。

后面所有命令都在源码目录里运行。本页的例子把下载缓存、构建输出和安装备份都放在 `~/erhai-macos` 下、源码目录之外：

| 目录 | 用途 |
| --- | --- |
| `~/erhai-macos/onepluspad-2pro-macos` | 源码 |
| `~/erhai-macos/inputs` | `--inputs`：下载缓存和构建产物缓存，以后的构建继续用 |
| `~/erhai-macos/build` | `--output`：构建输出，安装包在其中的 `bundle-<布局>` |
| `~/erhai-macos/install-1` | `--work`：第一次安装的备份，长期保留；以后每次安装换一个新目录 |

## 构建安装包

先选布局（`--layout`）。安装器默认把 Android 的 `userdata` 缩到 16 GiB；含 Linux 的布局把剩下的空间在 Linux 和 macOS 之间对半分。

| `--layout` | 装的系统 | 512 GB 机型 | 256 GB 机型 |
| --- | --- | --- | --- |
| `macos` | 只有 macOS（`userdata` 留 16 GiB 占位） | macOS 约 443 GiB | macOS 约 201 GiB |
| `android-macos` | 原厂 Android 和 macOS | Android 16 GiB，macOS 约 443 GiB | Android 16 GiB，macOS 约 201 GiB |
| `linux-macos` | Ubuntu 和 macOS | Linux 系统 60 GiB、数据约 162 GiB，macOS 约 221 GiB | Linux 系统 60 GiB、数据约 41 GiB，macOS 约 100 GiB |
| `android-linux-macos` | 原厂 Android、Ubuntu 和 macOS | Android 16 GiB，Linux 同上一行，macOS 约 221 GiB | Android 16 GiB，Linux 同上一行，macOS 约 100 GiB |

macOS 一栏是系统盘的大小；另有 1 GiB 的 `macos_esp` 和 8 MiB 的 `macos_nvram`。含 Linux 的布局只建好空的 Linux 分区，Ubuntu 要另外准备，见[装入 Ubuntu](#含-linux-的布局装入-ubuntu)。

**语言与地区**：装好的系统默认简体中文、中国时区，Wi‑Fi 按中国（CN）的规定工作，这些都在构建时决定。在别的国家使用，或要换掉默认账户，构建前写一个 recipe，用 `--recipe` 传入，格式见[构建说明](BUILD.md#自定义账户与文件)。

先加 `--dry-run` 只做检查、列出将执行的步骤：

```sh
tools/build bundle --prebuilt auto --layout macos \
  --inputs ~/erhai-macos/inputs --output ~/erhai-macos/build --dry-run
```

检查通过后去掉 `--dry-run` 构建：

```sh
tools/build bundle --prebuilt auto --layout macos \
  --inputs ~/erhai-macos/inputs --output ~/erhai-macos/build
```

| 参数 | 说明 |
| --- | --- |
| `--prebuilt auto` | 从与 `VERSION` 同号的 Release 下载预构建包。不加这个参数就是完整源码构建，检查会报缺少 SDK、KDK 和 Docker |
| `--layout` | 上表四种之一。安装时要用同一个布局 |
| `--disk-gib 256` | **256 GB 机型必须加。** 不加时按 512 GB 构建，安装器会拒绝这个安装包 |
| `--android-gib N`、`--linux-gib N` | 可选，自定 Android `userdata`（至少 16）和 Linux 总大小（至少 68，其中系统固定 60）的 GiB 数。用了的话，安装时要传同样的值 |
| `--inputs` | 可以是新建的空目录。下载的预构建包放在其中的 `prebuilt/v<版本>/`，构建产物缓存放在 `products/` |
| `--output` | 必须在源码目录之外。最好和 `--inputs` 在同一个文件系统上，否则系统盘的缓存会再复制一份到 `--inputs` |
| `--recipe` | 可选，设定账户、语言和区域（区域决定 Wi‑Fi 国家码），见上面的“语言与地区” |

构建的第一步检查主机程序、KVM、磁盘空间和输入，有问题时一次列出，什么都不构建：

```text
Preflight found 2 problem(s); nothing was built:
  - host: liblzfse not found (... Debian/Ubuntu package liblzfse1)
  - disk: /home has 20 GiB free; this build needs about 35 GiB
```

按[出错信息](#构建时)处理后重新运行。之后每一步打印一行 `==>`，成功时最后几行是：

```text
==> Preflight: host tools, KVM, disk space and inputs are in place (prebuilt release mode: no Xcode, KDK or Docker)
==> Hydrated prebuilt artifacts (…) from …
==> XNU kernel (reused)
==> RAM installer
==> Desktop with the system disk sized for the macos layout; up-to-date products are reused
==> Stage 0 boot selector
==> Install bundle
Bundle: /home/you/erhai-macos/build/bundle-macos
Preview the installation (read-only), then add --erase-android to install:
  python3 tools/install --serial SERIAL --bundle /home/you/erhai-macos/build/bundle-macos --layout macos --work /path/to/private-install
```

`Desktop` 一步最长：下载 Apple 的系统文件（打印进度）、解密，再在一个临时的 Linux 虚拟机里组装系统盘。出错时终端最后是 Python 的错误信息，往上找最后一行 `==>` 就知道是哪一步。用同一个输出目录重新运行同一条命令，已完成的产物会复用，没下载完的文件接着下载。

安装包在 `~/erhai-macos/build/bundle-<布局>`，约 22 GiB。里面有 Apple 的文件和这次构建的账户数据，只在自己的电脑上用，不要上传或分发。

## 安装

平板停在 bootloader fastboot，连上电脑。

### 先预览

```sh
python3 tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --layout macos --work ~/erhai-macos/install-1
```

预览不写盘。安装器用 `fastboot boot` 临时启动一个只读的 RAM 安装环境，经 USB 串口核对型号、项目号、序列号和分区表，检查启动固件能否从这台平板的设备树算出内存表，然后打印：

- 现在的分区表；
- `Proposed layout (all Android, Linux and macOS user data will be lost):` 和安装后的分区表；
- 一串 `PLAN` 行，是执行时会做的每一步；
- `Read-only plan. Add --erase-android to execute this destructive installation.`；
- `Returned to fastboot without issuing storage write commands.`，平板回到 fastboot。

`--work` 用一个新的空目录，放在源码目录之外；执行时安装器把备份存在这里。

**原厂 Android 启动分区从哪来**：安装器要保存一份原厂 Android 的 `boot_a`、`init_boot_a`、`vendor_boot_a`，恢复 Android 和含 Android 的布局都要用。预览里应有下面一种 `PLAN` 行：

| `PLAN` 行 | 来源 |
| --- | --- |
| `retain current stock triplet` | 平板是原厂分区表，直接用现在的三个分区 |
| `installer-device android-archive` | 平板已装 Ubuntu（有 `linux_rootfs`），取 Ubuntu 切换器存的原厂分区 |
| `copy original host Android triplet` | 用 `--android-backup` 指定的文件 |

平板上已经装过本项目时，一律加 `--android-backup`，指向上次安装时 `--work` 里的 `backup/android/`，例如 `--android-backup ~/erhai-macos/install-1/backup/android`。没有 Linux 的布局不加就会被拒；含 Linux 的布局不加时会去 Linux 分区里找 Ubuntu 切换器存的原厂分区，找不到要到执行时的备份一步才失败。这些文件必须是这台平板原厂的完整分区镜像，改过的 boot 不能当原厂备份。

上次安装的 `--work` 已经丢失时，可以从与平板上 Android 同一版本的完整更新包里提取 `boot.img`、`init_boot.img`、`vendor_boot.img`，改名为 `boot_a.img`、`init_boot_a.img`、`vendor_boot_a.img` 放进一个目录，作为 `--android-backup`；安装器会核对每个文件的大小和分区相同。

### 再执行

确认预览无误后加 `--erase-android` 执行。**这会清空 Android、Linux 和 macOS 的用户数据。**

```sh
python3 tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --layout macos --work ~/erhai-macos/install-1 --erase-android
```

如果预览时加了 `--android-backup`、`--android-gib` 或 `--linux-gib`，执行时也要加上。需要装好后第一次开机直接进某个系统时，可以加 `--next-boot macos|linux|android`（只能是这个布局里有的系统），只生效一次，不改菜单默认项。

### 安装过程中会发生什么

1. **校验安装包**：先对安装包里的文件算 SHA-256，这一步没有输出。
2. **核对平板**：读 fastboot 变量，启动 RAM 安装环境，核对平板，读取传感器校准。
3. **备份**：把分区表和 A 槽的三个启动分区下载到 `--work/backup/`，原厂 Android 启动分区放进 `backup/android/`。
4. **保护 `boot_a`**：把 RAM 安装环境写进 `boot_a` 并读回核对。从这里开始，任何复位都只会进入只读的 RAM 安装环境，不会在改过的分区上启动旧系统。
5. **改分区表并写盘**：擦除 `userdata` 和 `metadata`，写入 `macos_esp`、`macos_nvram` 和 `macos`；系统盘最后单独写头块。写 `macos` 的 `fastboot flash` 在结束前没有输出，单条命令最长 30 分钟。
6. **写本机文件**：把这台平板的身份和传感器校准包写进 ESP。
7. **试启动**：用 `fastboot boot` 临时启动新的启动镜像。平板进入 macOS 一次，最长 180 秒后自动复位回到 RAM 安装环境；电脑最多等 300 秒，这期间没有输出。
8. **写入 `boot_a`**：确认默认系统能正常启动后才写入 `boot_a`，整分区读回核对，然后打印 `Installation written and boot_a verified by temporary boot + full readback. Keep the host backup.`，平板重启进入默认系统。

这期间平板会自己重启几次。不要拔线、不要按键、不要中断命令；如果中断了，见[安装中途停下](#安装中途停下)。

终端输出每行开头的含义：

| 开头 | 含义 |
| --- | --- |
| `PLAN` | 预览中列出的、执行时会做的操作 |
| `SERIAL` | 在平板的 RAM 安装环境里执行的命令 |
| `HOST` | 在电脑上执行的 `fastboot` 命令，下一行是它的输出 |
| `WARNING` | 不影响继续的问题 |
| `NEXT` | 接下来需要你做的事 |

出错时最后是 Python 的错误信息，有用的是最后一行，例如 `ValueError: …`，按[出错信息](#出错信息)查。

### 会写哪些分区

| 分区 | 全新安装时 |
| --- | --- |
| `userdata`、`metadata` | 擦除。`userdata` 缩到 16 GiB 或 `--android-gib` 指定的大小 |
| `userdata` 之后的空间 | 重新划分：含 Linux 时建 `linux_rootfs`（60 GiB）和 `linux_data`；然后是 `macos_esp`（1 GiB）、`macos_nvram`（8 MiB）和 `macos` |
| `boot_a` | 先放 RAM 安装环境，试启动通过后写入最终的启动镜像，整分区读回核对 |
| `init_boot_a`、`vendor_boot_a` | 不写。含 Android 的布局要求它们是原厂内容，否则拒绝安装 |
| 原厂引导程序和固件（xbl、abl、tz、hyp、aop、devcfg、uefi）、Android 系统分区、B 槽、vbmeta、persist 和校准分区、dtbo、recovery、misc | 不写 |

## 装好以后

- **开机**：`macos` 布局直接进 macOS；多系统布局显示启动菜单，5 秒后进 macOS。
- **账户**：自动登录 `erhai`，密码 `yzddmr6`，是管理员。请在“终端”里运行 `passwd` 改掉密码。
- **核对版本**：在“终端”里运行 `sw_vers`，`ProductVersion` 应为 `27.3`，`BuildVersion` 应为 `26C62`；运行 `ioreg -p IODeviceTree -n chosen -r -l | grep system-firmware-version`，显示本项目的版本号和 12 位提交号。
- **传感器**：安装时打印过 `WARNING No sensor pack was built` 的，自动亮度和自动旋转是关的。用同一个安装包运行一次[升级](#用-update-升级)会补上，警告里给出了这条命令。
- **备份**：保留整个 `--work` 目录和这个安装包。恢复 Android、续跑安装都要用它们。
- **含 Linux 的布局**：Linux 分区是空的，按[装入 Ubuntu](#含-linux-的布局装入-ubuntu)处理。

## 升级

每次升级都先做这三步：

1. 保留旧的安装包。在同一个输出目录里构建会替换同名的 `bundle-<布局>`，而回退和续跑都要用旧的：

   ```sh
   mv ~/erhai-macos/build/bundle-macos ~/erhai-macos/bundle-macos-old
   ```

2. 更新源码：

   ```sh
   git fetch origin main
   git checkout --detach origin/main
   cat VERSION
   ```

3. 按[构建安装包](#构建安装包)构建新版本，布局、容量参数和 recipe 与已装的一致。

然后按新版本的更新记录选择[用 update 升级](#用-update-升级)或[只重装 macOS](#只重装-macos)。

### 从 0.12.x 或更早版本升级到 0.13.0

0.13.0 把系统换成了 macOS 27.3 正式版（26C62），`update` 会拒绝，报下面两条之一：

```text
The programs on the installed system volume differ from this bundle's (root_code_sha256); install anew
The installed system was built from other inputs than this bundle's (root_inputs_sha256: ...); install anew
```

必须重装一次 macOS，二选一：

- [只重装 macOS](#只重装-macos)：保留 Android、Linux 和它们的数据，清空 macOS 上的文件和设置；
- 按[安装](#安装)全新安装：清空整台平板。

两种方式都要加 `--android-backup`，指向上次安装时 `--work` 里的 `backup/android/`，见[先预览](#先预览)。装上 0.13.0 以后，不能再用 `update` 换回 0.12.x。

### 用 update 升级

`update` 只换启动组件：ESP 上的 `BOOT.BIN`、`VERSION`、`UniXNU.efi`（含 Linux 时还有 `Ext4Dxe.efi`），必要时还有 `boot_a`。它不改分区表，不擦 Android，不写 `macos` 分区上的系统盘，你的文件和设置都保留。前提是新版本的系统盘和已装的一样（同一个 macOS 版本、同样的组装方式、同样大小）；每个版本的更新记录写明能否 `update`。

只用来升级时可以在 `tools/build bundle` 上加 `--update-only`，输出 `update-<布局>`，不含系统盘，只能用于 `update`。平板进 fastboot，先预览：

```sh
python3 tools/install update --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/update
```

预览打印 `Installed VERSION: …`、`Candidate VERSION: …`、`Project image: … -> …`，以及 `boot_a: unchanged` 或 `boot_a: re-hook required`，最后是 `Read-only update plan. Add --execute to apply updates; the Android and macos partitions are untouched.`。不能升级时在这一步拒绝，什么都不写。再执行：

```sh
python3 tools/install update --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/update --execute
```

| 内容 | 升级时 |
| --- | --- |
| ESP 上的 `BOOT.BIN`、`UniXNU.efi` | 旧的先改名为 `BOOT.PREV.BIN`、`UniXNU.prev.efi`，再写入新的 |
| ESP 上的 `VERSION`、`Ext4Dxe.efi` | 换成新的 |
| `boot_a` | 与新安装包相同时不动；不同时先试启动新的启动镜像，确认能进系统后再写入并整分区读回核对，失败时恢复原来的 `boot_a` 和 ESP 文件 |
| 菜单配置 `EFI/UniXNU/unixnu.toml`、本机身份、传感器校准包 | 保留；没有传感器校准包时补上 |
| NVRAM、系统盘（含你的文件和设置）、Android、Linux、分区表 | 不动 |

被替换的文件先备份到 `--work/update-backup/<时间>/`，同一个 `--work` 可以反复用于升级。完成时打印例如 `ESP boot components updated. boot_a, Root and Data were not written.`，平板重启进入新版本。

项目自己的组件（图形驱动、Wi‑Fi 和蓝牙服务、相机应用、命令行工具、外设固件）都在 `BOOT.BIN` 里，所以 `update` 会一起更新它们，见[架构](ARCHITECTURE.md#项目映像)。

**回退**：新版本连续启动失败时，启动固件自动改用 `BOOT.PREV.BIN`，也就是上一个版本。也可以用旧安装包再运行一次 `update`，但只限系统盘相同的版本之间。

### 只重装 macOS

`update` 不能用时，可以只重装 macOS：保留 Android 和 Linux 连同数据，macOS 上的文件和设置清空。在安装命令上加 `--keep-android-linux`，`--layout` 与已装的一致，先预览：

```sh
python3 tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-android-linux-macos \
  --layout android-linux-macos --work ~/erhai-macos/install-2 --keep-android-linux \
  --android-backup ~/erhai-macos/install-1/backup/android
```

预览应显示 `Proposed layout (Android and Linux are kept; macOS user data will be lost):`、`PLAN GPT unchanged`，并且没有 `erase userdata`、`erase metadata`。确认后加 `--execute` 执行（不用 `--erase-android`）：

```sh
python3 tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-android-linux-macos \
  --layout android-linux-macos --work ~/erhai-macos/install-2 --keep-android-linux \
  --android-backup ~/erhai-macos/install-1/backup/android --execute
```

| 内容 | 只重装 macOS 时 |
| --- | --- |
| 分区表 | 不改 |
| Android 和 Linux 的数据（`userdata`、`metadata`、`linux_*`） | 保留 |
| macOS 的系统盘、ESP、NVRAM | 和全新安装一样重写，**macOS 上的文件和设置都会清空** |
| 本机身份和菜单配置 `EFI/UniXNU/unixnu.toml` | 先从 ESP 读出，重写 ESP 后写回 |
| `boot_a` | 已是新安装包的启动镜像时不动，否则和 `update` 一样先试启动再写入 |

条件：

- 平板已装 macOS，并且按安装包算出的各分区和平板上的完全一致。当初用过 `--android-gib` 或 `--linux-gib` 的，构建和安装都传同样的值；
- `--layout` 里有没有 Android 要和已装的一致，这条命令不增删系统；
- 加 `--android-backup`，见[先预览](#先预览)；
- `--work` 用一个新目录。

中途停下时，用同一个安装包和同一个 `--work` 运行 `resume`，同样用 `--execute`，见[安装中途停下](#安装中途停下)。

## 多系统

### 启动菜单

多系统布局开机显示 UniXNU 启动菜单，倒计时 5 秒后进默认系统（装好时是 macOS）。音量键上下移动，电源键确认；菜单里还有 `Restart`、`Power off` 和 `Fastboot`。`macos` 布局开机直接进 macOS，开机时按住音量键可以打开菜单。

在 Ubuntu 里可以用 `boot-switch list` 查看、用 `sudo boot-switch default macos|linux|android` 修改默认系统。倒计时是 ESP 上 `EFI/UniXNU/unixnu.toml` 里 `[boot]` 段的 `timeout`（秒，0 为不停留），要改就在 Ubuntu 里挂载 `/dev/disk/by-partlabel/macos_esp` 后编辑；升级会保留这个文件。macOS 看不到这个分区，所以没有 Ubuntu 的布局装好后不能改默认系统和倒计时，只能每次开机在菜单里选，或用下面的 `boot-switch next`。

### 在系统里切换

在 macOS 或 Ubuntu 里运行：

```sh
sudo boot-switch next linux
```

把 `linux` 换成 `macos`、`android` 或 `menu`（停在菜单）。这条命令在 PMIC 里记下一次性的启动请求后立即重启，加 `--no-reboot` 则等你自己重启。它不写 `boot_a`。macOS 的状态栏菜单里也有重启到 Ubuntu 或 Android 的按钮。

### 含 Linux 的布局：装入 Ubuntu

安装器建好 `linux_rootfs`（60 GiB）和 `linux_data` 两个空分区，本项目不提供 Ubuntu 镜像；原来的 Ubuntu 和数据不会保留。安装结束时，安装器打印装入 Ubuntu 的 `NEXT` 步骤：

1. 准备这台平板的 Ubuntu 根文件系统镜像和数据分区镜像，来自[一加平板 2 Pro 的 Ubuntu 项目](https://github.com/yzddmr6/onepluspad-2pro-mainline)。根文件系统里要有那个项目的切换器为 Ubuntu 存的启动文件（`/var/lib/erhai/switch/ubuntu/`）。
2. 在电脑上挂载根文件系统镜像，把本仓的启动切换组件装进去，它会生成启动菜单启动 Ubuntu 要用的 `/boot/erhai/`。`boot-switch` 要在平板上运行，所以用 arm64 交叉编译器编（Ubuntu 包 `gcc-aarch64-linux-gnu`）：

   ```sh
   sudo env DESTDIR=/mnt/rootfs CC=aarch64-linux-gnu-gcc tools/boot-switch/linux/install
   ```

3. 卸载镜像，平板在 fastboot 时按打印的命令擦除并刷入两个分区，例如：

   ```sh
   fastboot -s SERIAL erase linux_rootfs
   fastboot -s SERIAL -S 256M flash linux_rootfs /path/to/linux_rootfs.img
   fastboot -s SERIAL erase linux_data
   fastboot -s SERIAL -S 256M flash linux_data /path/to/linux_data.img
   ```

整个过程不写 `boot_a`。

### 不要接收 Android 的系统更新

含 Android 的布局装好后，不要在原厂 Android 里安装 ColorOS 更新。虚拟 A/B 更新会把新系统写进 A 槽的动态分区，菜单里的 Android 随之无法启动；之后的更新还可能改写 `boot_a`，启动菜单会消失。

也不要升级到 ColorOS 17。社区反馈它的 bootloader 进不了 fastboot，而本项目的安装、升级和恢复都从 fastboot 开始；还没解锁 Bootloader 时升级上去，就再也无法解锁。

## 恢复

几乎所有恢复都要用安装时存在电脑上的备份。先看平板停在哪，再按对应的一节做。

### 备份放在哪

| `--work` 里的位置 | 内容 | 用途 |
| --- | --- | --- |
| `backup/gpt.bin`、`backup/table.txt`、`backup/backup.json` | 安装前的分区表和它的记录 | 恢复 Android 时还原分区表 |
| `backup/current/` | 安装前 A 槽的 `boot_a.img`、`init_boot_a.img`、`vendor_boot_a.img` | 分区表还没改时回到原来的系统 |
| `backup/android/` | 原厂 Android 的这三个启动分区 | 恢复 Android；以后在没有 Linux 的布局上重装时作 `--android-backup` |
| `install-state.json` | 安装做到了哪一步 | 安装中断后 `resume` |
| `identity/IDENTITY.BIN` | 安装时为这台平板生成的身份 | 记录 |
| `update-backup/<时间>/` | 每次升级前的 ESP 文件，以及换过的 `boot_a.img` | 升级后出问题时回退 |

请保留每次安装和升级的整个 `--work` 目录，以及对应的安装包（恢复时要用其中的 `installer.img`）。这些备份只有分区表和启动分区，不含你的文件。B 槽不是回退方案。

### 平板开不了机

新版本连续启动失败时，启动固件先改用上一版的 `BOOT.PREV.BIN`；仍然失败时停在启动菜单，提示 `failed twice in a row; automatic boot paused`。这时可以在菜单里选别的系统或 `Fastboot`；进不了菜单时长按电源键强制重启，[进入 fastboot](#进入-fastboot)，然后：

- 先看平板现在的状态（只读，不写盘）：

  ```sh
  python3 tools/install inspect --serial SERIAL --installer-image ~/erhai-macos/build/bundle-macos/installer.img
  ```

  它启动 RAM 安装环境，打印当前分区表，检查内存表，然后回到 fastboot。
- 刚升级完出的问题：用旧安装包再运行一次 `update`（只限系统盘相同的版本之间）。
- 回到原厂 Android：见[恢复 Android](#恢复-android)，会清空数据。
- 重新安装：按[安装](#安装)重来，用新的 `--work`，会清空数据。

### 安装中途停下

安装器出错就停下，不重试写盘。看最后的输出判断进行到了哪一步；不确定时先运行上一节的 `inspect`。

| 进行到哪一步 | 平板停在哪 | 怎么回来 |
| --- | --- | --- |
| 预览，或执行时还没开始写 | RAM 安装环境；900 秒内电脑没有新命令就自动回到 fastboot | 什么都没改。等它回到 fastboot 后，`fastboot -s SERIAL reboot` 回到原来的系统 |
| `boot_a` 已换成 RAM 安装环境，分区表还没改 | 每次重启都进 RAM 安装环境，之后回到 fastboot | 刷回备份的 `boot_a`（命令见下） |
| 分区表已改好，擦除或刷写没做完 | 同上 | 用同一个安装包和 `--work` 运行 `resume`（命令见下） |
| 试启动没有通过 | 同上，`boot_a` 仍是 RAM 安装环境 | 运行一次 `resume`；再失败就[恢复 Android](#恢复-android)并提 Issue |
| 分区表没写完整 | 同上 | `resume` 会拒绝。不要再写任何分区，保留整个 `--work`，提 Issue 并附上安装器的完整输出 |

分区表还没改时，刷回备份的 `boot_a`：

```sh
fastboot -s SERIAL flash boot_a ~/erhai-macos/install-1/backup/current/boot_a.img
fastboot -s SERIAL reboot
```

分区表已改好时，用同一个安装包和同一个 `--work` 续跑。先不加 `--erase-android` 预览，确认后加上执行；只重装 macOS 的安装用 `--execute`。安装器出错时打印的 `resume` 命令可以直接用。

```sh
python3 tools/install resume --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/install-1
```

```sh
python3 tools/install resume --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --work ~/erhai-macos/install-1 --erase-android
```

`resume` 要求平板上的分区表与保存的计划完全相同，只做还没记录完成的步骤。它只用于还没投入使用的新安装，不能用来续跑已经日常使用的系统。

**不要自己擦除 `boot_a`**：这台平板的 ABL 在 `boot_a` 没有 AVB 尾部时拒绝 `fastboot boot`（`Load Error`），安装就没法继续。

### 恢复 Android

把平板恢复成安装前的分区表和原厂 Android。**会擦除 `userdata` 和 `metadata`。** 平板在 fastboot 时，先预览恢复计划：

```sh
python3 tools/install restore-android --serial SERIAL \
  --installer-image ~/erhai-macos/build/bundle-macos/installer.img \
  --backup ~/erhai-macos/install-1/backup
```

确认后加 `--erase-android` 执行：

```sh
python3 tools/install restore-android --serial SERIAL \
  --installer-image ~/erhai-macos/build/bundle-macos/installer.img \
  --backup ~/erhai-macos/install-1/backup --erase-android
```

`--backup` 用第一次安装时的 `--work/backup`，它记录的是本项目改动之前的分区表。安装器核对备份属于这台平板和这块磁盘，还原分区表，擦除 `userdata` 和 `metadata`，刷回原厂的三个启动分区，然后启动 Android，打印 `Original Android boot and saved GPT restored. Complete Android setup again.`。已擦掉的 Android 文件和之前的 Linux、macOS 都找不回来。Bootloader 保持解锁。

## 出错信息

下表按工具打印的信息开头查找。安装器出错时终端最后是 Python 的错误信息，看最后一行；构建检查的问题以 `  - ` 开头逐条列出。没有列出的信息，保留完整输出提 Issue，见[怎么取日志](FAQ.md#怎么取日志)。

安装器启动 RAM 安装环境之后出错时（预览也一样），平板留在 RAM 安装环境，900 秒内没有新命令就自动回到 fastboot。在那之前再运行安装器会停在 `HOST fastboot … getvar current-slot`，120 秒后报 `TimeoutExpired`；可以等它回到 fastboot，或长按电源键强制重启后再[进入 fastboot](#进入-fastboot)。

### 构建时

| 信息 | 含义 | 怎么办 |
| --- | --- | --- |
| `host: x86_64 Linux is required` | 不是 x86_64 Linux | 换一台 x86_64 Linux 电脑 |
| `host: Python 3.12 or newer is required` | Python 太旧 | 装 Python 3.12，用它运行：`python3.12 tools/build bundle …` |
| `host: … not found (…; Debian/Ubuntu package …)` | 缺少程序 | 装括号里写的包 |
| `host: tar is not GNU tar`、`host: a statically linked busybox is needed` | 缺 GNU tar 或静态 busybox | 装 `tar`、`busybox-static` |
| `host: liblzfse not found` | 缺 liblzfse | 装 `liblzfse1` |
| `host: Python package cryptography not found` | 缺 Python cryptography | 装 `python3-cryptography` |
| `host: /dev/kvm is missing or not readable and writable by this user` | KVM 不可用 | 在 BIOS 里打开虚拟化（Intel VT-x 或 AMD-V），运行 `sudo usermod -aG kvm $USER`，重新登录 |
| `input: … missing from …`、`host: docker not found`、`the Docker daemon is not usable` | 这是源码构建才要的 SDK、KDK 和 Docker | 多半是漏了 `--prebuilt auto`；确实要源码构建见[构建说明](BUILD.md) |
| `host: the C compiler finds no C library headers`、`host: libelf.so.1 not found` | 源码构建缺少编译工具 | 装 `libc6-dev`、`libelf1t64`，或改用 `--prebuilt auto` |
| `disk: … has N GiB free; this build needs about M GiB` | 输出目录空间不够 | 腾出空间，或把 `--output` 换到空间足够的盘 |
| `project: pins/kernel-build.lock.toml [container] image must end in …` | 源码被改过，和锁文件不一致 | 用未修改的发布版源码 |
| `Build outside the source repository to keep Apple and stock files local` | `--output` 在源码目录里 | 换到源码目录之外 |
| `argument --disk-gib: invalid choice` | 只支持 256 和 512 | 非标准容量用 `--disk-sectors`，见[构建说明](BUILD.md) |
| `Prebuilt release does not match this repository checkout` | 源码不是 Release 对应的版本 | 按[取得源码](#取得源码)用 `main` 分支；改过源码就用完整源码构建 |
| `Failed to download …`、`SHA-256 mismatch downloading …`、`… is missing …` | 预构建包下载失败或不完整 | 检查网络和代理后重新运行；也可以手动下载，见[构建说明](BUILD.md#预构建包) |
| `Prebuilt directory not found` | `--prebuilt` 给的本地目录不存在 | 改正路径 |
| `Prebuilt compliance gate failed` | 预构建包的内容不符合要求 | 不要使用这份文件，提 Issue |
| `…: the download keeps failing (…); run again to resume`、`…: incomplete download; run again to resume` | 从 Apple 下载中断 | 重新运行同一条命令，会接着下载 |
| `…: not enough free space in … for N MiB` | 下载或解密的空间不够 | 腾出空间后重新运行 |
| `…: no local header at …: the IPSW no longer has the pinned layout` | Apple 服务器上的文件变了 | 提 Issue；可以按[构建说明](BUILD.md#输入)把文件放进 `--inputs` |
| `set language and locale`、`desktop options require a user`、`invalid local account name`、`supply a nonempty account password` | `--recipe` 的 `[settings]` 写得不对 | 按[构建说明](BUILD.md#自定义账户与文件)改 |

### 安装器启动平板之前

| 信息 | 含义 | 怎么办 |
| --- | --- | --- |
| `argument action: invalid choice`、`unrecognized arguments` | 命令里有安装器不认识的参数 | 容量参数 `--disk-gib`、`--disk-sectors` 只在构建时用，安装器从平板读实际容量 |
| `--execute applies to update and install --keep-android-linux; …`、`update erases nothing and executes with --execute`、`--keep-android-linux applies to install, …` | 执行参数用错了 | 全新安装、`resume`、`restore-android` 用 `--erase-android`；`update` 和只重装 macOS 用 `--execute` |
| `--android-gib and --linux-gib apply to install`、`--linux-gib requires a Linux layout` | 容量参数用错了地方 | 只在安装（不含 `update`）时给，`--linux-gib` 只用于含 Linux 的布局 |
| `--next-boot … is not in layout …` | 这个布局里没有该系统 | 换一个布局里有的系统 |
| `Only active slot A is supported` | 活动槽是 B | 按[平板](#平板)里的办法回到 A 槽 |
| `Use bootloader fastboot, not fastbootd` | 平板在 fastbootd | `fastboot -s SERIAL reboot bootloader` |
| `Unlock the tablet before installation` | Bootloader 没解锁 | 先解锁 |
| `TimeoutExpired`（停在 `HOST fastboot … getvar`） | 平板不在 fastboot，或序列号写错 | 核对 `fastboot devices` |
| `… digest differs`、`… file size differs`、`Missing …` | 安装包损坏或不完整 | 重新构建，或重新复制安装包目录 |
| `Unknown bundle format`、`Expected installer bundle format 2` | 安装包和源码不是同一个版本 | 用同一份源码重新构建 |
| `An update bundle requires update without --installer-image` | 用 `--update-only` 的安装包做了安装 | 构建不带 `--update-only` 的完整安装包 |
| `This user cannot open the installer USB serial port`、`ModemManager is running …` | 没装 udev 规则，或是旧版 | 按提示装[udev 规则](#安装用的电脑)后重试 |

### 安装器核对平板和安装包时

| 信息 | 含义 | 怎么办 |
| --- | --- | --- |
| `Installer USB serial did not appear` | 120 秒内没有出现安装环境的 USB 串口 | 换数据线或 USB 口，Linux 确认 udev 规则已装、Windows 确认未被 `usbipd` 占用；仍不行用 `--port` 指定（Linux `/dev/ttyACM0`，macOS `/dev/cu.usbmodem…`，Windows `COM4`） |
| `Multiple serial devices; select one with --port` | 电脑上有多个可能的串口 | 用 `--port` 指定 |
| `Wrong tablet model`、`Wrong board project ID`、`Serial port belongs to a different tablet` | 不是受支持的机型，或 `--serial` 不是这台平板 | 核对型号和 `fastboot devices` 的序列号 |
| `The boot firmware cannot build a memory map from this tablet's device tree` | 启动固件无法处理这台平板的设备树 | 什么都没写。提 Issue |
| `Only supported UFS disk geometries …`、`Protected partition N differs …`、`Unrecognized partition layout`、`Unrecognized Android allocation` 等分区表检查 | 分区表被别的工具改过，安装器不认识 | 停止操作，不要自己改分区表，带完整输出提 Issue |
| `Bundle was built for a different layout` | `--layout` 和构建时不同 | 用构建时的布局 |
| `This bundle is for a N-byte macos partition; the plan gives M` | 安装包是按别的容量或分区大小构建的 | 按这台平板重新构建：256 GB 加 `--disk-gib 256`，用过 `--android-gib`、`--linux-gib` 的传同样的值 |
| `android-gib must be at least 16 GiB`、`linux-gib must be at least 68 GiB`、`The macos partition needs at least 64 GiB`、`No room for …`、`The system disk store needs …` | 分区大小不合规 | 调整 `--android-gib`、`--linux-gib`，并用同样的值重新构建 |
| `boot_a holds the Android kernel, and layout … would drop it`、`boot_a has no Android kernel, and layout … would add it` | 只重装 macOS 时布局和已装的不一致 | 用已装的布局；要增删 Android 就全新安装 |
| `The ESP has no EFI/DARWIN/IDENTITY.BIN`、`The ESP holds an unreadable …` | 上一次只重装 macOS 在写回身份前停下了 | 用那次的安装包和 `--work` 运行 `resume … --execute` |
| `Keeping Android and Linux needs partition N …` | 按这个安装包，只重装 macOS 会移动分区 | 传当初安装的 `--android-gib`、`--linux-gib`，并用同样的值重新构建；不要改成全新安装，除非你接受清空全部数据 |

### 写盘过程中

| 信息 | 含义 | 怎么办 |
| --- | --- | --- |
| `Backup already exists; choose a new --work directory and retain the old backup` | 这个 `--work` 用过了 | 换一个新目录，旧目录留着 |
| `Reinstallation needs the original --android-backup triplet` | 平板上没有原厂 Android 启动分区可取 | 加 `--android-backup`，指向上次安装的 `--work/backup/android`，见[先预览](#先预览) |
| `Supply a full original boot_a.img in --android-backup`（或 `init_boot_a`、`vendor_boot_a`） | `--android-backup` 目录里缺文件，或大小和分区不符 | 用完整分区大小的原厂镜像 |
| `boot_a holds the RAM installer that an earlier installation put there before it stopped` | 上次安装中途停下，`boot_a` 不是原厂的 | 按提示用上次的 `--android-backup`，或先刷回上次的 `backup/current/boot_a.img` |
| `Current boot is Linux; supply --android-backup`、`Current boot already carries Stage 0; supply --android-backup` | `boot_a` 不是原厂 Android | 加 `--android-backup` |
| `RuntimeError`，紧跟在 `SERIAL installer-device android-archive` 之后 | Linux 分区里没有 Ubuntu 切换器存的原厂 Android 启动分区 | 换一个新的 `--work`，加 `--android-backup` |
| `Live init_boot_a, vendor_boot_a differ from stock Android` | 含 Android 的布局要求这两个分区是原厂的 | 先恢复原厂 Android |
| `… transfer mismatch`、`… readback mismatch`、`Incomplete … backup` | USB 传输核对失败 | 换数据线或 USB 口。分区表没改时重新运行（换新的 `--work`），改了就 `resume` |
| `Fastboot has stale geometry for …` | fastboot 还在用旧的分区大小 | `fastboot -s SERIAL reboot bootloader` 后运行 `resume` |
| `Trial boot did not return to the RAM installer within 300 s` | 试启动后没有回到安装环境，`boot_a` 没写 | 长按电源键强制重启，进 fastboot，运行错误信息里给出的 `resume` 命令 |
| `Temporary boot of hooked boot_a did not clear the PMIC SDAM2 guard counters; boot_a was not written` | 试启动没有进到桌面，`boot_a` 没写 | 运行一次 `resume`；再失败就恢复 Android 并提 Issue |
| `boot_a readback differed from the written image` | 写入 `boot_a` 后读回不一致，安装环境已放回 `boot_a` | 按 `NEXT` 行运行 `resume` |
| `GPT verification failed`、`Written GPT differs from plan`、`Active slot changed` | 分区表或活动槽和预期不符 | 停止操作，保留 `--work`，带完整输出提 Issue |
| `Resume requires the original tablet and bundle`、`Live GPT differs from saved plan` | `resume` 用错了安装包、`--work` 或平板 | 用原来的安装包和 `--work` |
| `This installation erases userdata and metadata; resume it with --erase-android` | 全新安装的续跑用错了参数 | 用 `--erase-android` |
| `subprocess.CalledProcessError: … fastboot …` | 一条 fastboot 命令失败，原因在它上面的输出里 | 检查数据线和 USB 口，然后 `resume` |
| `WARNING No sensor pack was built` | 没读到传感器校准，安装继续 | 装好后用同一个安装包运行一次 `update` |

### 升级时

| 信息 | 含义 | 怎么办 |
| --- | --- | --- |
| `The installed system was built from other inputs than this bundle's (root_inputs_sha256 …); install anew` | 新版本换了系统盘（从 0.12.x 到 0.13.0 就是这样） | [只重装 macOS](#只重装-macos)或全新安装 |
| `The programs on the installed system volume differ from this bundle's (root_code_sha256); install anew` | 同上 | 同上 |
| `The installed system disk has another size than this bundle's; install anew`、`macos partition size differs from bundle` | 安装包的容量参数与已装的不同 | 用安装时的 `--disk-gib`、`--android-gib`、`--linux-gib` 重新构建 |
| `Linux presence differs from bundle layout` | 布局与已装的不同 | 用已装的布局重新构建 |
| `The ESP has no readable VERSION`、`Missing typed macOS partitions` | 平板上没有可识别的本项目安装 | 全新安装 |
| `boot_a does not carry the unified Stage 0 boot image; reinstall with a full bundle` | 已装的是很早的版本 | 全新安装 |
| `Temporary boot of updated boot_a did not clear the PMIC SDAM2 guard counters; original boot_a and ESP updates were rolled back` | 新的启动镜像没能进到桌面，已全部还原 | 什么都没变。提 Issue |
| `Trial boot of updated boot_a did not return to the RAM installer within 300 s` | 试启动没有回来 | 强制重启进 fastboot，按错误信息刷回备份的 `boot_a`，或重新运行 `update` |
| `Updated boot_a readback mismatch; restored original boot_a and ESP files` | 写入后读回不一致，已还原 | 检查数据线后重新运行 `update` |

### 恢复时

| 信息 | 含义 | 怎么办 |
| --- | --- | --- |
| `Backup belongs to a different tablet or disk` | 备份不是这台平板的 | 换成这台平板的备份 |
| `GPT backup differs from saved record`、`Original Android triplet backup differs` | 备份文件被改动或损坏 | 用完好的备份 |
| `Protected partitions differ from backup` | 原厂分区和备份时不同 | 停止操作，提 Issue |
| `Restored GPT is invalid`、`Restored GPT differs` | 还原的分区表没有通过检查 | 停止操作，保留备份，提 Issue |
