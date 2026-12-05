<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 安装、升级与恢复

[English](INSTALL.en.md)

本页讲第一次安装、换新版本，以及出了问题怎么回来。其他问题见 [FAQ](FAQ.md)。

> [!CAUTION]
> 安装会清空平板上的全部数据：Android、Linux、macOS 的用户数据都会丢失。安装器只备份分区表和启动分区，不备份你的文件。请先自己备份。

## 准备

**平板**：一加平板 2 Pro，型号 OPD2413，512 GB 版本（内存 12 GB 或 16 GB）；Bootloader 已解锁，当前活动槽是 A。不需要先装 Ubuntu。

**电脑**：

| 用途 | 要求 |
| --- | --- |
| 构建安装包 | x86_64 Linux 电脑，装有 Docker、Python 3.12 以上、Git、GNU patch、dpkg-deb；组装系统卷还要 QEMU 和可访问的 `/dev/kvm`，完整清单见[构建](BUILD.md)。在支持稀疏文件的 Linux 文件系统上留出约 70 GiB；构建时要能访问 Apple 和 GitHub |
| Apple 开发者文件 | Xcode 26.5 的 iPhoneOS SDK、Xcode 26.1 的 macOS SDK 和 Kernel Debug Kit 26.5.2，从 Apple Developer 网站下载，需要登录，放法见[构建的输入](BUILD.md#输入) |
| 安装 | Linux 或 macOS 电脑，Python 3.11 以上、fastboot，有权限访问 USB 串口。可以和构建用同一台 Linux 电脑 |
| 连接 | 一根 USB-C 数据线 |

Linux 电脑先装一次 udev 规则。它让安装器能访问平板的串口，并让 ModemManager 不去碰这个串口；没装或者是旧版时，安装器在启动平板之前就会提示。

```sh
sudo install -m 644 tools/installer/70-onepluspad-2pro-macos-installer.rules /etc/udev/rules.d/
sudo udevadm control --reload
```

**进 fastboot**：安装、升级和恢复都从 bootloader fastboot 开始，不要用 fastbootd。用解锁 Bootloader 时进 fastboot 的方法；已装 Ubuntu 时，也可以在 Ubuntu 里运行 `sudo reboot bootloader`。平板完全没有反应时，长按电源键强制重启。

**构建安装包**：安装包含 Apple 的文件和这台平板的输入，只给这台平板用，不能分发。按[构建的输入](BUILD.md#输入)准备好输入目录，让平板停在 fastboot 并连上电脑，然后运行（`--layout` 可选 `macos`、`android-macos`、`linux-macos`、`android-linux-macos`）：

```sh
tools/build bundle --inputs /path/to/inputs --output /path/to/build --layout macos --serial DEVICE_SERIAL
```

命令中途临时启动平板一次，只读取它的内存表，之后不再碰平板；输入目录里已有内存表时可以省略 `--serial`。安装包在 `/path/to/build/bundle-<layout>`。在 12 核、32 GB 内存的电脑上，不算下载约 1 小时；输入目录约 40 GB，构建目录约 70 GB。分步命令见[构建](BUILD.md#分步构建开发者)。

**会清空什么、不写什么**：

| 分区 | 安装时 |
| --- | --- |
| Android 的 `userdata`、`metadata` | 擦除；四种形态下 `userdata` 均缩到 16 GiB |
| `userdata` 之后的空间 | 重新分成 macOS 的三个分区；含 Linux 的形态与 macOS 平分这部分空间，另建 `linux_rootfs`（60 GiB）与 `linux_data` |
| `boot_a` | 先放 RAM 安装环境；分区与 ESP 全部写完并经 `fastboot boot` 临时启动核验默认系统后，一次性写入 Stage 0 启动镜像并整分区读回核对 |
| `init_boot_a`、`vendor_boot_a` | 安装、升级都不写；含 Android 形态若发现这两个分区不是原厂内容会拒绝安装并提示先恢复原厂 Android；恢复 Android 时刷回原厂三件套 |
| 原厂引导程序和固件（xbl、abl、tz、hyp、aop、devcfg、uefi）、Android 系统分区、B 槽、vbmeta、persist 和校准分区、dtbo、recovery、misc | 安装、升级都不写 |

## 安装

平板停在 bootloader fastboot，连上电脑。先不加 `--erase-android` 只读预览：

```sh
python3 tools/install --serial DEVICE_SERIAL --bundle /path/to/build/bundle-macos \
  --layout macos --work /path/to/private-install
```

预览用 `fastboot boot` 临时运行 RAM 安装环境，从 USB 串口核对机型、project ID、设备身份和分区表，打印新布局和写入命令，然后回到 fastboot，不写盘。串口有多个时加 `--port /dev/ttyACM0`（Linux）或 `/dev/cu.usbmodem…`（macOS）。

确认无误再加上 `--erase-android` 执行。**这是重新分区安装，会清空 Android、Linux 和 macOS 的用户数据。** 写盘之前，安装器把分区表和启动分区备份到 `--work/backup/` 并核对传输完整，见[备份放在哪](#备份放在哪)。原厂 Android 的三个启动分区：已有 Linux 时取自 `erhai-switch` 存档（只读挂载），原厂布局时就是当前的三个分区；启动分区改过、或之前只装过 macOS 时，用 `--android-backup /path/to/original-android` 指定这台平板原厂的 `boot_a.img`、`init_boot_a.img`、`vendor_boot_a.img`，改过的 boot 不能当原厂备份。`--work` 放在项目目录之外，每次安装用新的目录，不覆盖之前的备份。

安装器接受已知的 512 GB 原厂布局及已有的单/双/三系统布局，不认识的直接拒绝。四种形态的空间分配如下：

| `--layout` | 分配 | 开机 |
| --- | --- | --- |
| `macos` | `userdata` 16 GiB 占位；ESP 1 GiB、系统卷 48 GiB、macOS Data 约 395 GiB | 默认直进 macOS；按住音量键打开启动菜单 |
| `android-macos` | Android `userdata` 16 GiB；ESP 1 GiB、系统卷 48 GiB、macOS Data 约 395 GiB | 统一菜单切换 macOS 与原厂 Android |
| `linux-macos` | `userdata` 16 GiB 占位；Linux 系统 60 GiB + 数据约 162 GiB；macOS Data 约 173 GiB | 统一菜单切换 macOS 与 Ubuntu（UEFI 直启） |
| `android-linux-macos` | Android `userdata` 16 GiB；Linux 系统 60 GiB + 数据约 162 GiB；macOS Data 约 173 GiB | 统一菜单切换 macOS、Ubuntu 与原厂 Android |

每台平板的身份在安装时生成：安装器在电脑上随机生成 ECID（XNU 由它算出硬件 UUID，蓝牙地址也由它派生）、本地管理的 Wi‑Fi 地址（同时作为 NVRAM ROM）、10 位序列号和 17 位 MLB，以 v2 格式写进 ESP 的 `EFI/DARWIN/IDENTITY.BIN`，开机时由加载器填进设备树和 NVRAM；`--work/identity/` 留一份。所以同一个安装包装多台平板，各台的硬件标识和网络地址都不同。重新安装会生成新的身份。

自动亮度和自动旋转要用这台平板的传感器校准包：安装器在只读的 RAM 环境里读取 `persist` 里的传感器注册表和 SoC 标识，和随仓的原厂传感器配置合成，写进 ESP。读不到时给出警告、继续安装，这时没有自动亮度和自动旋转；以后用同一个安装包[升级](#升级)会再试一次。

### 只装 macOS

```sh
python3 tools/install --serial DEVICE_SERIAL --bundle /path/to/build/bundle-macos \
  --layout macos --work /path/to/private-install --erase-android
```

备份完成后，安装器把 RAM 安装环境写进 `boot_a` 并读回核对，改分区表，擦除 `userdata` 和 `metadata`，写入 macOS 的三个分区和本机身份/传感器文件，先用 `fastboot boot` 临时启动新 `boot_a` 验证默认系统健康，再一次性写入 `boot_a`、整分区读回核对并重启。开机进入桌面，默认账户见 [FAQ](FAQ.md#默认账户和密码是什么)。

### 多系统

1. 按所选形态安装（`android-macos`、`linux-macos` 或 `android-linux-macos`）：

   ```sh
   python3 tools/install --serial DEVICE_SERIAL --bundle /path/to/build/bundle-android-linux-macos \
     --layout android-linux-macos --work /path/to/private-install --erase-android
   ```

   含 Android 的形态由 `tools/boot-hook.py --android` 在 `boot_a` 内保留原厂 Android v4 内核；充电和 recovery 模式自动直进原厂内核。

2. 含 Linux 的形态安装完成后，将 `tools/boot-switch/linux/install`（`DESTDIR=<mounted-rootfs>`）装入你的 Ubuntu 根文件系统以生成 `/boot/erhai/`，再按终端输出的 `fastboot erase` 与 `fastboot -S 256M flash` 命令刷入 `linux_rootfs` 与 `linux_data`，全程不再改写 `boot_a`。

3. 日常切换：开机按住音量键唤起 `UniXNU` 菜单，或在 macOS / Ubuntu 内运行 `sudo boot-switch next macos|linux|android|menu`；在 Ubuntu 内查看或修改默认系统用 `boot-switch list` / `sudo boot-switch default macos|linux|android`（macOS 下不改写 `macos_esp`，需改默认项可在 Ubuntu 内或直接编辑 `unixnu.toml`）。

## 升级

已装好的系统换成新版本，用 `tools/install update`。**它只更新 ESP 上的启动组件：不擦 Android，不写 `boot_a`、系统卷和 Data，不改分区表**，你的文件和设置都留着。

| 内容 | 升级时 |
| --- | --- |
| ESP 上的 `BOOT.BIN`、`VERSION`、`UniXNU.efi`（及含 Linux 时的 `Ext4Dxe.efi`） | 旧的 `BOOT.BIN` 与 `UniXNU.efi` 先轮转为 `BOOT.PREV.BIN` 与 `UniXNU.prev.efi`，再原子写入新版本 |
| ESP 上的 `EFI/UniXNU/unixnu.toml` | 保留用户已有的菜单配置，升级不改写也不补写 |
| ESP 上的其他固件、校准文件和身份文件 | 保留；没有传感器校准包时补写；身份文件缺失时生成 v2，若是旧版 v1 则保留原有 ECID 与 Wi‑Fi 地址、补齐序列号和 MLB 后升级为 v2，在更新启动组件之前写入 |
| `boot_a`、系统卷（`macos_root`）、Data（你的文件和设置）、Android、Linux、分区表 | 不动 |

项目自己的组件（图形插件、Wi‑Fi 和蓝牙服务、相机应用、命令行工具、外设固件）在 `BOOT.BIN` 的只读项目映像里，装在 `/opt/erhai`；`/usr/local/bin` 里的命令和“应用程序”里的应用是指向它的链接，每次启动时自动核对，这些目录照常可写。从更早的版本升级时，旧版本留在这些目录里的项目文件，第一次启动时移到 `/private/var/db/erhai-relocated/`，不会删除。

安装器按已装的 `VERSION` 判断能不能升级，不能就拒绝，什么都不写：

- `boot_a` 须带有与本安装包一致的 Stage 0 与板级 UEFI；旧版非 BM3 安装或 `stage0` / `uefi-esp` 已变化时拒绝升级并提示重装。
- 新安装包的系统卷和 Data 容量要和已装的一样。安装器核对系统卷的代码身份（全部程序的代码签名哈希）、构建输入（Apple 系统映像、系统卷里的文件和组装脚本）和 Data 长度，不要求镜像逐字节相同，所以重新克隆仓库、换目录重建之后照样能升级。换系统卷或者改 Data 容量要重新安装。
- ESP 上没有可识别的 `VERSION` 时拒绝，不猜兼容性。

按[准备](#准备)构建新版本的安装包，布局和已装的一致；平板进 fastboot，先预览、再执行：

```sh
python3 tools/install update --serial DEVICE_SERIAL --bundle /path/to/new-bundle \
  --work /path/to/private-update
python3 tools/install update --serial DEVICE_SERIAL --bundle /path/to/new-bundle \
  --work /path/to/private-update --execute
```

两条命令都先显示已装的版本和新版本，包括项目映像的标识 `project_sha256`。执行时先把旧的 ESP 启动组件备份到 `--work/update-backup/<时间>/`（每次升级一个目录，同一个 `--work` 可以反复使用）；若 ESP 上缺少身份文件或仍为旧版 v1，则先在保留原有 ECID 与 Wi‑Fi 地址的前提下写出 v2 身份文件，再将旧 `BOOT.BIN` / `UniXNU.efi` 轮转为 `.PREV`，写 `.NEW` 文件、同步并改名；缺少传感器校准包时一并补写。完成后平板自动重启进新版本。旧写法 `--erase-android` 在这里和 `--execute` 等效。

**回退**：新版本连续两次未能进入桌面时，启动管理器会自动尝试 `BOOT.PREV.BIN` 与 `UniXNU.prev.efi` 并停在菜单；也可以保留旧的安装包，用旧安装包再运行一次 `update` 换回旧版。

## 恢复

几乎所有恢复都要用安装时存在电脑上的备份。先看平板停在哪，再按对应的一节做。

### 备份放在哪

安装和升级时，安装器把备份存在电脑上 `--work` 指定的目录里：

| 位置 | 内容 | 什么时候用 |
| --- | --- | --- |
| `backup/gpt.bin`、`backup/table.txt`、`backup/backup.json` | 安装前的分区表和它的记录 | 恢复 Android 时还原分区表 |
| `backup/current/` | 安装前 A 槽的 `boot_a.img`、`init_boot_a.img`、`vendor_boot_a.img` | 分区表还没改时回到原来的系统 |
| `backup/android/` | 原厂 Android 的这三个启动分区 | 恢复 Android；带 Android 形态在主机合成 `boot_a` |
| `install-state.json` | 安装做到了哪一步 | 安装中断后续跑 |
| `identity/IDENTITY.BIN` | 安装时为这台平板生成的 v2 身份（ECID、Wi‑Fi 地址/ROM、序列号和 MLB） | 记录；ESP 上的身份文件丢了时可以照它补回 |
| `update-backup/<时间>/` | 每次升级前的 `BOOT.BIN`、`VERSION`、`UniXNU.efi` 等 ESP 组件；升级补写或升级 v1 身份时备份的 `IDENTITY.BIN.prev` 与写出的 `IDENTITY.BIN` | 升级以后出问题时对照、回退 |

要保留每次安装和升级的整个 `--work` 目录，以及对应的安装包（恢复时要用里面的 RAM 安装环境 `installer.img`）。这些备份是恢复 Android 的唯一依据，只有分区表和启动分区，**不含你的文件**。B 槽不是回退方案。

### 平板开不了机

macOS 的启动守卫在开机 180 秒时检查 WindowServer 是否已执行，没有就复位；尝试计数连续两次未清零时，`UniXNU.efi` 会自动尝试 `BOOT.PREV.BIN` 与 `UniXNU.prev.efi` 并停在菜单等待选择。进不了桌面时可开机按住音量键打开菜单选 `Fastboot`，或强制重启[进 fastboot](#准备)，然后：

- **刚升级完出的问题**：用旧安装包运行一次 `update`，见[升级](#升级)的回退。
- **先看看平板现在的状态**：下面的命令只读，启动 RAM 安装环境核对机型、打印当前分区表，然后回到 fastboot，不写盘。

  ```sh
  python3 tools/install inspect --serial DEVICE_SERIAL \
    --installer-image /path/to/bundle/installer.img
  ```

- **回到原厂 Android**：见[恢复 Android](#恢复-android)。会清空数据。
- **重新安装**：按[安装](#安装)重来一遍，用新的 `--work`。会清空数据。

### 安装中途停下

安装器出错就停下，不重试写盘。平板停在下面几种状态之一：

| 进行到哪一步 | 平板停在哪 | 怎么回来 |
| --- | --- | --- |
| 只读预览，或者写盘之前 | RAM 安装环境；会话结束，或主机 900 秒没有发来命令后，回到 fastboot | 什么都没改。`fastboot reboot` 回到原来的系统 |
| `boot_a` 已换成 RAM 安装环境，分区表还没改 | 每次重启都进 RAM 安装环境，之后回到 fastboot | 刷回备份的 `boot_a`，回到原来的系统（命令见下） |
| 分区表已改好，擦除或刷写没做完 | 同上 | 用同一个安装包和同一个 `--work` 运行 `resume`（见下） |
| 分区表没写完整 | 同上 | `resume` 会拒绝。当前分区表仍能通过检查时，按[恢复 Android](#恢复-android) 还原保存的分区表；否则不要再写任何分区，保留整个 `--work` 目录，提 Issue 并附上安装器的完整输出 |
| 最终 `boot_a` 临时启动核验未通过 | 同上（`boot_a` 仍为 RAM 安装环境） | 修复问题后用同一个 `--work` 运行 `resume`，或按[恢复 Android](#恢复-android) 还原 |

不确定分区表有没有改，先运行上一节的 `inspect`。分区表还没改时，刷回备份的 `boot_a`：

```sh
fastboot -s DEVICE_SERIAL flash boot_a /path/to/private-install/backup/current/boot_a.img
fastboot -s DEVICE_SERIAL reboot
```

分区表已改好时，从 fastboot 续跑（不加 `--erase-android` 只读核对）：

```sh
python3 tools/install resume --serial DEVICE_SERIAL --bundle /path/to/bundle \
  --work /path/to/private-install --erase-android
```

`resume` 要求平板上分区表的几何、类型、名字、唯一 GUID 和属性都与保存的计划相同；不再改表、不覆盖备份，只做还没记录完成的擦除和刷写。一步做完、主机还没记下时中断，这一步会重做，所以 `resume` 只用于首次安装、还没投入使用的分区，不能续跑已经日用的数据卷。

改分区表之前，安装器把旧的 `boot_a` 完整备份，换成带 AVB 尾部、填满整个分区的 RAM 安装环境，整分区读回核对后才改表，所以之后任何复位都只进只读的 RAM 安装环境，不会在已改的分区上启动旧系统。**不要自己擦除 `boot_a`**：这台平板的 ABL 在 `boot_a` 缺 AVB 尾部时拒绝 `fastboot boot`（`Load Error`），安装就没法继续。只要主机还在发命令，传输再慢 RAM 会话也不会中途结束。

### 恢复 Android

把平板恢复成安装前的分区表和原厂 Android。**会擦除 `userdata` 和 `metadata`。** 平板在 fastboot 时，先去掉 `--erase-android` 查看恢复计划，再执行：

```sh
python3 tools/install restore-android --serial DEVICE_SERIAL \
  --installer-image /path/to/installer.img --backup /path/to/private-install/backup \
  --erase-android
```

安装器核对备份所属的设备、磁盘和保留分区，把 RAM 安装环境写进 `boot_a`、临时启动它恢复保存的分区表，再用 fastboot 擦除 `userdata` 和 `metadata`、刷回原厂 A 槽三件套（`boot_a` 最后写），然后启动 Android。恢复的是**安装前保存的分区表**：备份来自双系统或三系统时，那些分区仍会存在。已擦掉的 Android 文件和之前的 Linux、macOS 文件系统都找不回来。启动后重新完成 Android 设置；Bootloader 保持解锁，电脑上的备份继续留着。

### 多系统切换

- **启动时选系统**：开机按住音量键打开 `UniXNU` 菜单，音量上/下移动，电源键确认（菜单底部可直接选 `Fastboot`）。
- **系统内切到另一系统**：在 macOS 或 Ubuntu 内运行 `sudo boot-switch next macos|linux|android|menu` 后正常重启；切换只写入保留内存信箱，不改写 `boot_a`。在 Ubuntu 内查看或修改默认系统用 `boot-switch list` 与 `sudo boot-switch default macos|linux|android`。
