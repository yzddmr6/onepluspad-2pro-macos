<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 安全说明

[English](SECURITY.en.md)

这是使用自编内核和驱动的开发移植，不能提供原厂 Apple 设备的安全保证。请勿在此系统保存敏感数据。

- Bootloader 必须解锁，合体镜像默认使用 AVB NONE；可用本地密钥签名，但不建立 Apple 的硬件信任链。
- [板级配置](boards/erhai/board.toml) 使用开发启动策略（`lp-sip0=2`、`lp-sip1=1`），不启用 Apple CTRR，boot manifest hash 为占位值。不能据此宣称完整 SIP、密封启动或 Apple 安全启动保护。
- 内核集合及信任缓存由本地构建组装，允许项目驱动和图形组件；支持 ad-hoc 签名的 arm64 程序。保留 AMFI 参数不等于恢复原厂信任链，也不表示所有 AMFI 检查都被关闭。
- 默认桌面配方自动登录，账户为 `erhai`，初始密码为 `yzddmr6`。部署前通过私有配方设置独立密码，并保护包含账户种子的构建输出。
- 没有 Apple 安全隔区（Secure Enclave）。系统设置的解锁框等 LocalAuthentication 凭据检查，由 Apple 的 AppleCredentialManager 以软件模式（`acm_fastsim=1`）在内核中完成，没有硬件隔离。内核中的 `AppleKeyStore` 提供蓝牙守护进程（`bluetoothd`）所需的系统钥匙包，以及供 `secd`（数据保护钥匙串）与 `applekeystored`（`user.kb` 加载与解锁）使用的逐 UID 纯软件用户钥匙包；包装采用 8 字节截断 SHA-256 MAC 加 SHA-256 计数器模式异或流（非硬件 SEP 密封，也非 RFC 3394），密钥派生自设备树 `/chosen/unique-chip-id`（ESP 上未密封的设备身份 `IDENTITY.BIN`），无硬件防重放或物理隔离；重装系统或设备身份改变后，已配对的蓝牙设备和用户数据保护钥匙串条目均会失效。依赖真实 SEP 硬件的通行密钥（硬件绑定）和 SecureToken 不受支持。
- FileVault 不受支持。系统分区只读和专用分区写入规则是防误写措施，不提供静态数据加密。USB 调试通道及内核日志会暴露系统信息；仅连接可信主机。

`tools/build boot`、`tools/build desktop` 和 `tools/build bundle` 默认传入 `piano-usb-shell=0 piano-usb-hid=0`，不启用 USB root shell 和远程 HID 注入。开发时使用唯一选项 `--development` 启用两者；root shell 无认证，仅连接可信主机。已有 Data 上的 shell 服务受启动参数控制；开发种子还须包含 `pianousb-shell` 用户态服务。USB 网络、内核诊断控制台仍保留，这不是关闭全部 USB 调试。

## 报告问题

请通过本仓库 GitHub 页面的私密漏洞报告（Security → Report a vulnerability）报告本项目代码中的漏洞，不要在公开 issue 中附漏洞利用细节、凭据或设备私有数据。不承诺响应时限。

报告应含受影响的源码提交、最小复现和影响范围；去掉账户、校准与密钥信息。修复可用后再协调公开细节。
