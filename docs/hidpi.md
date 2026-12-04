<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 内置屏幕 HiDPI

屏幕保持 `native-gop-display-builtin=1`，保留亮度滑块及系统的「更大字体／默认／更多空间」界面。内部屏幕的 ProductID 使用 SkyLight 所需的内置显示器编码，使显示覆盖配置能匹配这块屏幕。

当前显示配置的应用绘制密度为 2×，GPU 合成桌面。DPU 的四条 VIG/QSEED 管线将该画布缩放至 3392×2400 面板；200% 的画布恰好等于面板像素，直接扫描。GPU 合成的光标随桌面帧一同扫描；另外提供带占用检查的 DMA4/DMA5 光标路径，该路径需单独记录真机验证结果。没有 CPU 桌面缩放回退；硬件拒绝时记录 `hardware-scale-refusals`，不会将低清 CPU 合成作为成功呈现。

百分比以 3392×2400 为 100%，逻辑宽高取最接近的整数。配置仅提供以下五个 2× HiDPI 选项：

| 缩放 | 逻辑桌面 | GPU 渲染画布 |
| --- | --- | --- |
| 150% | 2261×1600 | 4522×3200 |
| 175% | 1938×1371 | 3876×2742 |
| 200%（默认） | 1696×1200 | 3392×2400 |
| 225% | 1508×1067 | 3016×2134 |
| 250% | 1357×960 | 2714×1920 |

面板分辨率与 DSI 时序不随缩放改变。非整数比例需要重采样；200% 是逐像素对应的 2× 模式。原生按钮的目标顺序为「更大字体 250% → 225% → 默认 200% → 更多空间 175%」；150% 保留在分辨率列表。系统在「显示所有分辨率」中另外生成的 1× 模式也不属于上表的 HiDPI 档位。

225% 和 250% 的当前画布小于面板，DPU 会将它们放大。这两档虽然是 2× HiDPI，也不能称为「先高于面板分辨率绘制再缩小」或无损。2× 表示每个逻辑单位对应的绘制像素数，并不是 GPU 的开关。

修正 `get_dot_pitch` 的英寸换算为精确的 25.4 mm。此前误用 25.46 mm，使这块 274 mm 宽面板上报 315 DPI；正确取整结果为 314 DPI。macOS 27 的原生推荐组件会过滤有效密度达到 180 DPI 的档位，旧值使 175% 刚好被过滤。修复保留 1938×1371 的逻辑桌面和 3876×2742 的 GPU 画布，不修改面板物理尺寸，也不修改系统组件。

验证边界：五档 QSEED 缩放已在修复前的临时启动中逐档验证。修复后的 DPI 换算通过 ASan/UBSan 单元检查；在 macOS 27 原生推荐组件的离线模型中，旧值重现三档按钮，新值返回上述四档并保持 200% 为默认。2026-12-03 已将修复后的驱动安装到平板并从正常启动路径启动：真机原生推荐目录返回上述四档，全部为 2× HiDPI，175% 尺寸未变，200% 同时是默认档和当前档；默认档密度读回 314 DPI。内置屏幕标记、亮度读写和原生图标视图偏好也已验证。本次通过原生组件 API 读取目录，未进行设置界面的可视点击遍历或长时间压力测试。

后续 review 修复了 GPU 超时后的缩放帧重试、请求版本和图像范围校验，并缓存同档位的寄存器设置。原生 ROI 后方的内存对齐余量不再误判为缩放，带源偏移的裁剪仍必须走硬件。这些修复已从正常安装路径启动并通过逐档切换和受控关屏／恢复检查；缩放桌面切档期间 CPU 复制计数未增加。另一次关屏记录的一帧空画面复制不属于桌面重采样。

## 与原生 Retina 的对齐边界

本实现沿用 macOS 原生的逻辑坐标、2× backing、AppKit 文字／图像资源和 WindowServer 合成流程。原生按钮保持「250% → 225% → 默认 200% → 175%」，150% 仍只放在分辨率列表。这里的百分比用于描述相对于面板的界面大小，不会变成 1.75×、2.25× 或 2.5× 的应用 backingScaleFactor。

不引入 3× 应用绘制密度、窗口私有方法覆写、额外虚拟显示器或另写的桌面重采样器。参照 [Apple 的 backingScaleFactor 定义](https://developer.apple.com/documentation/appkit/nswindow/backingscalefactor)：高分辨率缩放模式的 backingScaleFactor 为 2.0，但这不保证 backing 像素与面板像素一一对应。200% 之外的档位仍需面板映射，不能将原生 HiDPI 或原生按钮等同于所有档位无损。

当前已验证的设备适配通过四条 DPU QSEED 管线完成面板映射；其滤波设置为双线性。这个硬件适配不改变 AppKit 的 2× 逻辑，但也不是与 MacBook 滤波效果相同的证明。尚未进行与参照 MacBook 的文字、细线、位图和滚动场景对照；现阶段不宣称画质已完全一致，也不将对 Apple 内部滤波器的猜测写成实现事实。

进一步修改以复用 macOS 原生合成流程、补齐硬件驱动契约为目标。验收需要分别记录系统实际选择的 2× 模式、GPU 合成与扫描输入尺寸、是否发生二次缩放、滤波及色彩处理，并在条件允许时比较实际画面。仅改变驱动容量、模式名称或缓存位图尺寸均不代表画质对齐完成。

## 安装显示配置

先构建并安装包含此显示驱动的启动文件，再在平板 macOS 的仓库根目录运行：

```sh
sudo tools/display-hidpi
```

安装器检查 OnePlus Pad 2 Pro 的 NativeGopDisplay 及其 `hardware-scale-api=3` 支持标记，然后仅写 macOS Data 卷上的显示配置。旧驱动没有该标记时拒绝安装。重启后生效。`tools/display-hidpi --check` 只检查设备、驱动支持和配置，不执行安装。

配置路径为 `/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-610/DisplayProductID-8750`。删除该文件并重启可恢复系统自动生成的尺寸。

## 硬件边界与恢复

缩放仅接管已验证的四条 VIG、线性 BGRA、全屏输出路径。源分割使用统一的 21 位相位进度，避免四条管线分别取整产生接缝。SMMU 每个映射窗口增至 64 MiB，保留四个窗口与末尾保护页；光标当前使用的窗口不能被淘汰。

只有 DMA4/DMA5 未被任一 CTL 使用、四个混合器几何匹配且目标混合层空闲时，才启用硬件光标。光标支持预乘透明度、屏幕边缘裁剪及左右半屏交界。源几何、缩放寄存器、光标管线、混合器与活动管线掩码均保存原值，回到启动帧缓冲及错误恢复时还原。

此处的单条逻辑显示管线容量表示提交给 IOMFB 的完整桌面画布；物理扫描仍由四条 VIG 分担。渲染容量包括150% 画布及行对齐余量，不改变面板时序。

同档位换缓冲不再重复写 QSEED 和未改变的光标寄存器；地址、步长及提交同步照常更新。缓存记录已写入的影子寄存器状态，切档、时序变更与唤醒会使其失效，失败回滚也会恢复尚未成功锁存的设置。主机模型中，同几何翻页的 QSEED 写入从 100 次降为 0 次；这不是实际帧率提升的测量。

GPU 未完成的缩放帧保持等待；完成后的重试仍走硬件缩放。已经由 DPU 扫描的刷新请求直接保留当前画面，不误报为硬件拒绝。内核原始扫描诊断接口暂不重建 QSEED 缩放或独立光标的合成结果；这些目标返回 `ENOTSUP`，不会将未经变换的裁剪画布冒充完整屏幕。

## 主机测试

在已应用驱动补丁的源码树中，令 `STAGED_PACKAGE` 指向其 `package` 目录：

```sh
mkdir -p /tmp/erhai-display-tests
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$STAGED_PACKAGE/NativeGopDisplay" \
  drivers/soc/display/tests/density.cpp -o /tmp/erhai-display-tests/density
/tmp/erhai-display-tests/density
python3 drivers/soc/display/dpu/board-header.py boards/erhai/board.toml \
  /tmp/erhai-display-tests/ErhaiDpuBoard.h
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I /tmp/erhai-display-tests -I "$STAGED_PACKAGE/PianoDpu" \
  drivers/soc/display/tests/scaling.cpp -o /tmp/erhai-display-tests/scaling
/tmp/erhai-display-tests/scaling
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I /tmp/erhai-display-tests -I "$STAGED_PACKAGE/PianoDpu" \
  drivers/soc/display/tests/hardware-cursor.cpp -o /tmp/erhai-display-tests/cursor
/tmp/erhai-display-tests/cursor
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$STAGED_PACKAGE/NativeGopDisplay" \
  drivers/soc/display/tests/scale-policy.cpp -o /tmp/erhai-display-tests/scale-policy
/tmp/erhai-display-tests/scale-policy
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I /tmp/erhai-display-tests -I "$STAGED_PACKAGE/PianoDpu" \
  drivers/soc/display/tests/scanout-state.cpp -o /tmp/erhai-display-tests/scanout-state
/tmp/erhai-display-tests/scanout-state
```

缩放测试检查五档源范围、分割相位连续性、寄存器还原与硬件版本拒绝；光标测试检查半屏分割、裁剪、混合、寄存器还原与管线占用拒绝。原有 `PianoDpu/tests/dpu_flip_host.cpp` 和 `NativeGopDisplay/tests/gop_host.cpp` 继续检查映射、翻页故障恢复与呈现时序。主机模型不能代替真机面板观察。

`scale-policy` 复现 GPU 超时后的刷新式重试，并检查未完成的 fence、旧扫描画面、待重试的新帧、原生 ROI 的内存余量及源偏移。`scanout-state` 检查宽度溢出、短请求结果字段边界、原始快照限制、寄存器缓存失效和未锁存设置的回滚。DPU 主机测试另覆盖缓存图像大小变化、光标请求版本、页数溢出及光标窗口固定保护。

macOS 27 上还可运行原生推荐组件的离线回归测试。它仅创建进程内的合成显示对象，不设置实际分辨率，不修改偏好，也不访问平板；私有组件的 ABI 不匹配时拒绝运行。此组件不是驱动的运行依赖。

```sh
xcrun clang++ -std=c++20 -O2 -framework Foundation \
  -I "$STAGED_PACKAGE/NativeGopDisplay" \
  drivers/soc/display/tests/native-picker.mm -o /tmp/erhai-display-tests/native-picker
/tmp/erhai-display-tests/native-picker
```

`tests/native-catalog.m` 则读取实际显示器的原生推荐目录，输出默认档、当前档和每档的逻辑／渲染尺寸、DPI、2× 标记。它不创建合成显示器，不修改分辨率或偏好。用相同 SDK 编译后，在平板的图形会话中运行：

```sh
xcrun clang -O2 -arch arm64 -framework Foundation \
  drivers/soc/display/tests/native-catalog.m -o /tmp/erhai-display-tests/native-catalog
/tmp/erhai-display-tests/native-catalog
```
