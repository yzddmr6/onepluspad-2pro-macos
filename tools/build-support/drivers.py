#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the board's native driver objects against this build of XNU."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import tomllib

PROJECT = Path('/project')
WORK = Path.cwd()
INPUTS = Path('/build/driver-inputs')
NATIVE = INPUTS / 'native'
K27 = NATIVE / 'tooling/k27'
PACKAGE = NATIVE / 'package'
DRIVERS = PROJECT / 'drivers'
OUTPUT = Path('/build/native-kexts')
INCLUDE = OUTPUT / 'include'
PIN = tomllib.loads((PROJECT / 'pins/kernel-build.lock.toml').read_text())
GLUE = K27 / 'NativeKextGlue.cpp'
os.environ['PIANO_K27_TREE'] = str(WORK)


def run(*args, **kwargs):
    subprocess.run([str(a) for a in args], check=True, **kwargs)


def stage_common_headers():
    INCLUDE.mkdir(parents=True, exist_ok=True)
    for src in (DRIVERS / 'common/smmu/Sm8750SmmuLock.h', DRIVERS / 'common/smmu/DramStage1.h',
                DRIVERS / 'soc/frametrace/FrameTrace.h'):
        dst = INCLUDE / src.name
        if not dst.is_file() or dst.read_bytes() != src.read_bytes():
            dst.write_bytes(src.read_bytes())


def replace_exact(text, old, new, label):
    if text.count(old) != 1:
        raise ValueError(f'Unexpected {label} source (expected 1 match for {old!r})')
    return text.replace(old, new)


def compile_driver(name, sources, includes=(), defines=(), descriptor=None, destination=OUTPUT):
    stage_common_headers()
    if (INPUTS / PIN['mac_sdk']['directory']).is_dir():
        sdk_headers()
    target = destination / name
    shutil.rmtree(target, ignore_errors=True)
    run('python3', K27 / 'build-native-kext.py', name, *sources, GLUE, '--obj', 'native-obj',
        '--out', target, *(v for path in includes for v in ('-I', path)),
        *(v for define in defines for v in ('-D', define)))
    objects = target / 'objects.json'
    if name == 'PianoA830':
        run('python3', K27 / 'coalesce-weak.py', objects, target / 'coalesced')
        objects = target / 'coalesced/objects.json'
    spec = json.loads((descriptor or K27 / 'kext' / (name + '.json')).read_text())
    if name in ('NativeUfs', 'PianoDwc3'):
        spec.setdefault('libraries', {})['com.unixnu.driver.ARMPlatformStandIn'] = '1.0.0'
    spec['objects'] = str(objects)
    (destination / (name + '.json')).write_text(json.dumps(spec, indent=2) + '\n')


def _ensure_link(dst, src):
    if dst.is_symlink() and os.readlink(dst) == str(src):
        return
    if dst.exists() or dst.is_symlink():
        dst.unlink()
    dst.symlink_to(src)


def sdk_headers():
    stage_common_headers()
    sdk = INPUTS / PIN['mac_sdk']['directory']
    headers = sdk / 'System/Library/Frameworks/Kernel.framework/Headers'
    (INCLUDE / 'IOKit').mkdir(parents=True, exist_ok=True)
    for group in ('storage', 'graphics', 'hidsystem', 'hid', 'hidevent'):
        _ensure_link(INCLUDE / 'IOKit' / group, headers / 'IOKit' / group)
    _ensure_link(INCLUDE / 'IOKit/network', DRIVERS / 'common/network/include')
    _ensure_link(INCLUDE / 'HIDDriverKit', headers / 'HIDDriverKit')
    _ensure_link(INCLUDE / 'TargetConditionals.h', sdk / 'usr/include/TargetConditionals.h')
    return headers


def display_abi():
    run('make', '-C', INPUTS / 'lzfse', '-j' + os.environ.get('JOBS', '8'))
    decompress = NATIVE / 'tooling/k273/decompress-kernelcache.py'
    # Keep its IM4P parser and fat-slice checks, run the pinned Linux LZFSE decoder.
    linux_tool = INPUTS / 'decompress.py'
    source = replace_exact(decompress.read_text(), "'/usr/bin/compression_tool', '-decode', '-a', 'lzfse'",
                           "str(Path(__file__).parent / 'lzfse/build/bin/lzfse'), '-decode'", 'decompress')
    linux_tool.write_text(source)
    for key in ('display_reference', 'desktop_collection'):
        pin = PIN[key]
        out_bin = INPUTS / (key + '.bin')
        out_bin.unlink(missing_ok=True)
        run('python3', linux_tool, INPUTS / 'apple' / pin['build'] / pin['member'], out_bin,
            '--sha256', pin['sha256'])
    ref = INPUTS / 'display_reference.bin'
    base = INPUTS / 'desktop_collection.bin'
    family = 'com.apple.iokit.IOMobileGraphicsFamily'
    classes = ['IOMobileFramebuffer', 'IOMobileFramebufferLegacy', 'IOMFBSwapIORequest']
    run('python3', NATIVE / 'tooling/k273/check-family-abi.py', '--vtables-only', ref, base,
        *(f'{cls}@{family}' for cls in classes))
    header = INCLUDE / 'IOMobileFramebufferABI.h'
    header.unlink(missing_ok=True)
    run('python3', WORK / 'scripts/gen-iomfb-abi.py', ref, header)
    lines = header.read_text().splitlines(keepends=True)
    updated = []
    hits = 0
    for line in lines:
        if ('iomfbLegacyState' in line or 'static_assert' in line) and '0x1dd8' in line:
            line = line.replace('0x1dd8', '0x23a0')
            hits += 1
        updated.append(line)
    if hits < 1:
        raise ValueError('Unexpected IOMobileFramebufferABI.h offset layout')
    header.write_text(''.join(updated))


def graphics():
    policy = tomllib.loads((PROJECT / 'boards/erhai/board.toml').read_text())['gpu']
    (INCLUDE / 'ErhaiGpuPolicy.h').write_text(
        '// SPDX-License-Identifier: BSD-2-Clause-Patent\n#pragma once\n'
        f'#define ERHAI_GPU_PASSIVE_MC {policy["thermal_passive_mc"]}\n'
        f'#define ERHAI_GPU_HYSTERESIS_MC {policy["thermal_hysteresis_mc"]}\n')
    # The driver and the shared headers it includes come from their own pin (pins/gpu.lock.toml), not the native checkout.
    pin = tomllib.loads((PROJECT / 'pins/gpu.lock.toml').read_text())['source']
    with tempfile.TemporaryDirectory(dir='/build') as tmp:
        stage = Path(tmp)
        archive = stage / 'gpu.tar'
        run('git', '-C', '/build/gpu-source', 'archive', '--output', archive, pin['commit'],
            'package/PianoA830', 'package/include')
        with tarfile.open(archive) as files:
            files.extractall(stage, filter='data')
        for name in ('a830-board', 'smoothness', 'irq-platform', 'fault-report', 'diagnostics-sysctl', 'frame-trace'):
            run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', stage,
                '-i', PROJECT / 'drivers/soc/gpu' / (name + '.patch'))
        compile_graphics(stage / 'package/PianoA830')


def compile_graphics(root):
    a = root / 'adreno830'
    soc = a / 'platform/sm8750'
    kits = root / 'kits'
    board = root / 'board'
    units = ('UserClient Submit Ring Vm Memory Cpu SmmuMemory SmmuContext GmuContext GpuContext GmuMemory '
             'Timer Pwrup Firmware FirmwareDefaults Sha256 KernelTime').split()
    sources = [a / ('NativeAdreno' + n + '.cpp') for n in units]
    sources += [a / 'Adreno830Status.cpp']
    sources += [a / ('A830' + n + '.cpp') for n in
                'Smmu GmuFirmware Gmu Votes Hfi Cp Zap Irq Fence SelfTest PowerState Recovery Dcvs'.split()]
    sources += [a / 'NativeAdrenoPublish.cpp', a / 'Adreno830Start.cpp']
    sources += [soc / ('Sm8750' + n + '.c') for n in 'GpuPower Rpmh Scm SocInfo AossQmp Llcc Tsens'.split()]
    sources += [kits / 'AdrenoPM4/AdrenoPM4.c', *sorted((kits / 'ArmSmmu4K').glob('ArmSmmu4K*.c'))]
    sources += [board / n for n in ['PianoA830.cpp', 'PianoA830Board.cpp', 'PianoA830Survey.cpp']]
    gpu = DRIVERS / 'soc/gpu'
    # The driver's shared headers come from its own pin (root.parent), ahead of the native checkout's package/include.
    compile_driver('PianoA830', [*sources, gpu / 'VendorFirmware.cpp'],
                   [a, soc, kits / 'ArmSmmu4K', kits / 'AdrenoPM4', board, INCLUDE, gpu, root.parent / 'include'],
                   ['ADRENO830_MACOS'])


def backlight():
    panel = DRIVERS / 'board/erhai/backlight'
    run(sys.executable, panel / 'generate.py', PROJECT / 'boards/erhai/board.toml', INCLUDE / 'ErhaiBacklightBoard.h')
    compile_driver('PianoBacklight', [panel / 'Backlight.cpp'], [INCLUDE, PACKAGE / 'PianoBacklight'],
                   descriptor=panel / 'PianoBacklight.json')
    with tempfile.TemporaryDirectory(dir='/build') as tmp:
        stage = Path(tmp)
        archive = stage / 'display.tar'
        run('git', '-C', NATIVE, 'archive', '--output', archive, 'HEAD', 'package/NativeGopDisplay',
            'package/PianoDpu', 'package/common/PianoIrq.h', 'package/PianoDp/DpFake.h',
            'package/include', 'package/PianoBacklight/PianoBacklightClient.h', 'package/PianoTouch/PianoTouchClient.h')
        with tarfile.open(archive) as files:
            files.extractall(stage, filter='data')
        run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', stage,
            '-i', DRIVERS / 'soc/display/gop-brightness.patch')
        shutil.copyfile(PROJECT / 'userland/gop-shot/GopShot.h', stage / 'package/NativeGopDisplay/GopShot.h')
        shutil.copyfile('/build/display-headers/PianoGpuQualificationDisplay.h', stage / 'package/include/PianoGpuQualificationDisplay.h')
        shutil.copyfile('/build/display-headers/PianoTouchClient.h', stage / 'package/PianoTouch/PianoTouchClient.h')
        adapter = DRIVERS / 'soc/display/dpu'
        run(sys.executable, adapter / 'board-header.py', PROJECT / 'boards/erhai/board.toml',
            INCLUDE / 'ErhaiDpuBoard.h')
        for name in (
            'dpu/erhai-dpu.patch',
            'display-smoothness.patch',
            'gop-native-scaling.patch',
            'hidpi-board-limits.patch',
            'hidpi-cpu-fallback.patch',
            'hidpi-gop-shot.patch',
            'frame-trace.patch',
        ):
            run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', stage,
                '-i', DRIVERS / 'soc/display' / name)
        dpu = stage / 'package/PianoDpu'
        compile_driver('PianoDpu', [dpu / n for n in ('PianoDpu.cpp', 'DpuFlip.cpp', 'DpuSlices.cpp')],
                       [INCLUDE], ['PIANO_DPU_IOSURFACE_CACHE_MODE=1'], descriptor=adapter / 'PianoDpu.json')
        compile_driver('NativeGopDisplay', [stage / 'package/NativeGopDisplay/NativeGopDisplay.cpp'],
                       [INCLUDE], ['NATIVE_GOP_IOMFB_ABI=2'])


def storage_driver(persistent=False):
    includes = [INCLUDE, WORK / 'out/x12377/xnu-m/osfmk']
    defines = ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1', 'NATIVE_UFS_SM8750=1',
               'NATIVE_UFS_POLL_ONLY=1', 'NATIVE_UFS_UNVERIFIED_ROOT=1']
    if persistent:
        defines.append('NATIVE_UFS_DATA_WRITES=1')
    compile_driver('NativeUfs', [DRIVERS / 'soc/ufs/NativeUfs.cpp'], includes, defines,
                   destination=Path('/build/persistent-kexts') if persistent else OUTPUT)


def usb_host():
    import shutil
    board = PROJECT / 'boards/erhai/board.toml'
    host = DRIVERS / 'soc/usb/host'
    pin = tomllib.loads((PROJECT / 'pins/usb-host.lock.toml').read_text())['source']
    checkout = Path('/build/usb-host-upstream')
    run(sys.executable, host / 'board-header.py', board, INCLUDE / 'ErhaiUsbHostBoard.h')
    with tempfile.TemporaryDirectory(dir='/build') as tmp:
        stage = Path(tmp)
        archive = stage / 'usb-host.tar'
        run('git', '-C', checkout, 'archive', '--output', archive, pin['commit'],
            'package/PianoUsbHost', 'package/PianoXhciHost', 'package/PianoDwc3', 'package/PianoPower',
            'package/include', 'package/common', 'data/usb-xhci', 'tooling/k27/xhci-abi.py',
            'tooling/k27/k27_tree.py', 'tooling/k27/kext/PianoUsbHostStackA2.json')
        with tarfile.open(archive) as files:
            files.extractall(stage, filter='data')
        for name in ('erhai-usb-host.patch', 'erhai-usb-host-loan.patch', 'session-lifecycle.patch', 'nub-interrupt.patch',
                     'host-role.patch', '../patches/usb-shared.patch', 'smmu-dram.patch',
                     'dock-power.patch', 'stack-a2-match.patch', 'handoff-cancel.patch'):
            run('patch', '--batch', '--fuzz=0', '-p1', '-d', stage, '-i', host / name)
        pkg = stage / 'package'
        compile_driver('PianoUsbHost', [pkg / 'PianoUsbHost/PianoUsbHost.cpp'],
                       [pkg / name for name in ('PianoUsbHost', 'PianoDwc3', 'PianoPower', 'include')] + [INCLUDE],
                       descriptor=host / 'PianoUsbHost.json')
        abi = stage / 'tooling/k27/xhci-abi.py'
        base = INPUTS / 'desktop_collection.bin'
        out = OUTPUT / 'PianoXhciHost'
        shutil.rmtree(out, ignore_errors=True)
        out.mkdir(exist_ok=True)
        obj = out / 'PianoXhciHost.o'
        thunks = out / 'xhci-thunks.o'
        run(sys.executable, abi, 'check-kc', base)
        run(sys.executable, abi, 'header', '--out', out)
        run(sys.executable, K27 / 'build-native-kext.py', 'PianoXhciHost', pkg / 'PianoXhciHost/PianoXhciHost.cpp',
            '-I', out, '--obj', 'native-obj', '--out', out)
        run(sys.executable, abi, 'thunks', obj, '--out', out)
        run('/usr/lib/llvm-21/bin/clang', '-target', 'arm64e-apple-ios', '-c', out / 'xhci-thunks.S', '-o', thunks)
        run(sys.executable, abi, 'check-object', obj, '--thunks', thunks)
        run(sys.executable, abi, 'check-imports', base, '--objects', obj, thunks, '--descriptor', host / 'PianoXhciHost.json')
        (out / 'objects.json').write_text(json.dumps([str(obj), str(thunks)]))
        spec = json.loads((host / 'PianoXhciHost.json').read_text())
        spec['objects'] = str(out / 'objects.json')
        (OUTPUT / 'PianoXhciHost.json').write_text(json.dumps(spec, indent=2))
        shutil.copyfile(stage / 'tooling/k27/kext/PianoUsbHostStackA2.json', OUTPUT / 'PianoUsbHostStackA2.json')


def usb_driver():
    board = tomllib.loads((PROJECT / 'boards/erhai/board.toml').read_text())
    (INCLUDE / 'ErhaiUsbRepeater.inc').write_text(''.join(
        f'{{0x{reg:02x}, 0x{value:02x}}},\n' for reg, value in board['usb']['repeater']['tuning']))
    headers = INPUTS / PIN['mac_sdk']['directory'] / 'System/Library/Frameworks/Kernel.framework/Headers'
    with tempfile.TemporaryDirectory(dir='/build') as tmp:
        stage = Path(tmp)
        # Start from the pin even if an older build modified this checkout.
        archive = stage / 'usb.tar'
        run('git', '-C', NATIVE, 'archive', '--output', archive, 'HEAD', 'package/PianoDwc3',
            'package/PianoUsbHost/SmmuIdentity.h', 'package/common/PianoIrq.h')
        with tarfile.open(archive) as files:
            files.extractall(stage, filter='data')
        for patch in ('erhai-usb.patch', 'usb-output-queue.patch', 'usb-wedge-recovery.patch',
                      'usb-host-repeater.patch', 'usb-acm-rx.patch', 'usb-shared.patch', 'usb-smmu-dram.patch',
                      'usb-handoff-cancel.patch'):
            run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', stage,
                '-i', DRIVERS / 'soc/usb/patches' / patch)
        usb = stage / 'package/PianoDwc3'
        compile_driver('PianoDwc3', [usb / 'PianoDwc3.cpp', usb / 'PianoUsbNet.cpp'],
                       [usb, *(PACKAGE / d for d in ('PianoKeyboard', 'PianoBacklight', 'PianoBluetooth', 'PianoPower')),
                        INCLUDE, headers], ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1'])

    usb_host()


def input_driver():
    board = tomllib.loads((PROJECT / 'boards/erhai/board.toml').read_text())['input']
    (INCLUDE / 'ErhaiInputBoard.h').write_text(
        '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
        '#pragma once\n'
        f'#define ERHAI_INPUT_PON_PPID {board["pon_ppid"]:#x}u\n'
        f'#define ERHAI_INPUT_PON_POWER_BIT {board["pon_power_bit"]:#x}u\n'
        f'#define ERHAI_INPUT_PON_VOL_UP_BIT {board["pon_vol_up_bit"]:#x}u\n'
        f'#define ERHAI_INPUT_PON_VOL_DOWN_BIT {board["pon_vol_down_bit"]:#x}u\n'
        f'#define ERHAI_INPUT_GPIO_PPID {board["gpio_ppid"]:#x}u\n'
        f'#define ERHAI_INPUT_GPIO_VOL_DOWN_BIT {board["gpio_vol_down_bit"]:#x}u\n'
        f'#define ERHAI_INPUT_GPIO_VOL_UP_BIT {board["gpio_vol_up_bit"]:#x}u\n')
    with tempfile.TemporaryDirectory(dir='/build') as tmp:
        stage = Path(tmp)
        archive = stage / 'input.tar'
        run('git', '-C', NATIVE, 'archive', '--output', archive, 'HEAD', 'package/PianoInput',
            'package/common/PianoIrq.h', 'package/include/PianoPowerContract.h',
            'package/include/PianoDisplayFollow.h', 'package/include/PianoSpmi.h')
        with tarfile.open(archive) as files:
            files.extractall(stage, filter='data')
        run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', stage,
            '-i', DRIVERS / 'board/erhai/input/erhai-buttons.patch')
        inp = stage / 'package/PianoInput'
        compile_driver('PianoInput', [inp / 'PianoInput.cpp'],
                       [inp, stage / 'package/include', INCLUDE],
                       ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1', 'ERHAI_INPUT_BOARD=1', 'PIANO_KEXT_NAME="PianoInput"'])


def platform_standin():
    compile_driver('ARMPlatformStandIn', [PACKAGE / 'ARMPlatformStandIn/ARMPlatformStandIn.cpp',
                   PACKAGE / 'ARMPlatformStandIn/UsbCableKeys.cpp',
                   PACKAGE / 'PianoUsbHostStandIn/PianoUsbHostStandIn.cpp',
                   DRIVERS / 'common/smmu/Sm8750SmmuLock.cpp',
                   DRIVERS / 'common/platform/SepManagerStandIn.cpp',
                   DRIVERS / 'common/platform/KeyStoreStandIn.cpp',
                   DRIVERS / 'common/platform/DiagnosticDataReadOnly.cpp'])
    # AppleCredentialManager's library for the Secure Enclave this SoC lacks (SepManagerStandIn.cpp),
    # and the system-keybag-only AppleKeyStore service needed for bluetoothd link-key persistence.
    descriptor = OUTPUT / 'ARMPlatformStandIn.json'
    spec = json.loads(descriptor.read_text())
    spec['stands_in_for'].append('com.apple.driver.AppleSEPManager')
    spec.setdefault('personalities', {})['AppleKeyStore'] = {
        'CFBundleIdentifier': 'com.unixnu.driver.ARMPlatformStandIn',
        'IOClass': 'AppleKeyStore',
        'IOMatchCategory': 'AppleKeyStore',
        'IOProviderClass': 'IOResources',
        'IOResourceMatch': 'IOKit',
        'IOUserClientClass': 'AppleKeyStoreUserClient',
    }
    local = json.loads((DRIVERS / 'common/platform/ARMPlatformStandIn.json').read_text())
    spec['personalities'].update(local['personalities'])
    descriptor.write_text(json.dumps(spec, indent=2) + '\n')


def policy_driver():
    with tempfile.TemporaryDirectory(dir='/build') as tmp:
        stage = Path(tmp)
        archive = stage / 'policy.tar'
        run('git', '-C', NATIVE, 'archive', '--output', archive, 'HEAD', 'package/PianoPolicy')
        with tarfile.open(archive) as files:
            files.extractall(stage, filter='data')
        run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', stage,
            '-i', DRIVERS / 'common/policy/policy-hardening.patch')
        policy = stage / 'package/PianoPolicy'
        source = policy / 'PianoPolicy.cpp'
        source.write_text(replace_exact(source.read_text(), '"PianoKeyboard", "IOPMPowerSource"',
                                        '"ErhaiKeyboard", "IOPMPowerSource"', 'policy cover service'))
        compile_driver('PianoPolicy', [source], [policy, INCLUDE], ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1'])


def bluetooth_driver():
    pin = tomllib.loads((PROJECT / 'pins/bluetooth.lock.toml').read_text())['source']
    stage = Path('/build/bluetooth/kernel-source')
    stage.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir='/build/bluetooth') as tmp:
        root = Path(tmp) / 'source'
        root.mkdir()
        archive = root / 'bt.tar'
        run('git', '-C', '/build/bluetooth-upstream', 'archive', '--output', archive, pin['commit'],
            'package/PianoBluetooth', 'package/PianoPower/FatVolume.c', 'package/PianoPower/FatVolume.h',
            'package/PianoPower/SpmiObserver.h', 'package/PianoKeyboard/CmdDb.h',
            'package/include/PianoPowerContract.h')
        with tarfile.open(archive) as files:
            files.extractall(root, filter='data')
        archive.unlink()
        run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', root,
            '-i', DRIVERS / 'soc/bluetooth/erhai-bluetooth.patch')
        if stage.exists():
            for stale in stage.iterdir():
                if stale.is_dir():
                    import shutil
                    shutil.rmtree(stale)
                else:
                    stale.unlink()
        for child in root.iterdir():
            child.rename(stage / child.name)
    board_header = Path('/build/bluetooth/ErhaiWifiBoard.h')
    run(sys.executable, DRIVERS / 'soc/wifi/board-header.py', PROJECT / 'boards/erhai/board.toml', board_header)
    bt = stage / 'package/PianoBluetooth'
    wcn_inc = Path('/build/wifi/kernel-source/package/include')
    if not (wcn_inc / 'PianoWcnRails.h').is_file():
        raise FileNotFoundError(f'Missing staged PianoWcnRails.h at {wcn_inc}')
    includes = ['/build/bluetooth', bt, DRIVERS / 'soc/bluetooth', wcn_inc, stage / 'package/PianoPower',
                stage / 'package/PianoKeyboard', stage / 'package/include', INCLUDE]
    sources = [bt / 'PianoBluetooth.cpp', bt / 'BtFirmware.c', bt / 'QbtTty.c',
               stage / 'package/PianoPower/FatVolume.c']
    compile_driver('PianoBluetooth', sources, includes, ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1'],
                   descriptor=DRIVERS / 'soc/bluetooth/PianoBluetooth.json')


def video_driver():
    video = DRIVERS / 'soc/video'
    pin = tomllib.loads((PROJECT / 'pins/video.lock.toml').read_text())['source']
    with tempfile.TemporaryDirectory(dir='/build') as temp:
        root = Path(temp)
        archive = root / 'video.tar'
        run('git', '-C', '/build/video-source', 'archive', '--output', archive, pin['commit'],
            'package/PianoVideo', 'package/include', 'package/common')
        with tarfile.open(archive) as files:
            files.extractall(root, filter='data')
        run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', root,
            '-i', video / 'erhai-video.patch')
        run(sys.executable, video / 'video-pin.py', PROJECT / 'boards/erhai/board.toml', root / 'ErhaiVideoBoard.h')
        package = root / 'package'
        vpu = package / 'PianoVideo'
        common = package / 'common'
        sources = [vpu / name for name in ('PianoVideo.cpp', 'FatVolume.c', 'QcomMdt.c', 'Sm8750Scm.c',
                   'vt/PianoVideoVTParavirt.cpp', 'vt/PianoVideoVTHost.cpp')]
        sources += [common / name for name in ('PianoFirmware.cpp', 'PianoFirmwareCore.c', 'PianoFirmwareZlib.c')]
        compile_driver('PianoVideo', sources, [root, vpu, common, package / 'include', INCLUDE],
                       ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1'], descriptor=video / 'PianoVideo.json')
    # VT registers its Apple-named classes only when the boot argument enables them.
    objects = OUTPUT / 'PianoVideo'
    vt = objects / 'PianoVideoVTParavirt.o'
    late = objects / 'PianoVideoVTParavirt.late.o'
    run('/usr/lib/llvm-21/bin/llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
        '--globalize-symbol=__GLOBAL__sub_I_PianoVideoVTParavirt.cpp', vt, late)
    late.replace(vt)


def sensors_driver():
    sdk_headers()
    folder = DRIVERS / 'soc/sensors'
    pin = tomllib.loads((PROJECT / 'pins/sensors.lock.toml').read_text())['source']
    with tempfile.TemporaryDirectory(dir='/build') as tmp:
        root = Path(tmp)
        archive = root / 'source.tar'
        run('git', '-C', '/build/sensors-upstream', 'archive', '--output', archive, pin['commit'],
            'package/PianoSensors', 'package/PianoAuto', 'package/include')
        with tarfile.open(archive) as files:
            files.extractall(root, filter='data')
        for patch in ('erhai-sensors.patch', 'service-lifecycle.patch'):
            run('patch', '--batch', '--fuzz=0', '-p1', '-d', root, '-i', folder / patch)
        pkg = root / 'package'
        sensors = pkg / 'PianoSensors'
        run(sys.executable, folder / 'board-header.py', PROJECT / 'boards/erhai/board.toml',
            sensors / 'ErhaiSensorsBoard.h')
        auto = pkg / 'PianoAuto'
        sources = [sensors / 'PianoSensors.cpp', *sorted(sensors.glob('*.c')), auto / 'AutoStream.c']
        compile_driver('PianoSensors', sources, [sensors, auto, pkg / 'include', INCLUDE],
                       ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1'], descriptor=folder / 'PianoSensors.json')


def touch_driver():
    common = ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1']
    touch = DRIVERS / 'board/erhai/touch'
    stage_common_headers()
    run(sys.executable, touch / 'board-header.py', PROJECT / 'boards/erhai/board.toml', INCLUDE / 'TouchBoard.h')
    compile_driver('ErhaiTouch', [touch / 'Nt36536.cpp'], [INCLUDE, PACKAGE / 'common'], common, touch / 'ErhaiTouch.json')


def extra_driver(name):
    if name in ('torch', 'dp'):
        run(sys.executable, DRIVERS / 'soc' / name / 'compile.py')
        return
    root = Path('/build/camera')
    shutil.rmtree(OUTPUT / 'PianoCamera', ignore_errors=True)
    run(sys.executable, DRIVERS / 'soc/camera/board-header.py', PROJECT / 'boards/erhai/board.toml', root / 'ErhaiCameraBoard.h')
    run(sys.executable, DRIVERS / 'soc/camera/build-kext.py',
        WORK / 'out/x12377/build/xnu/native-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json',
        root / 'package', root / 'tooling/k27/NativeKextGlue.cpp', root, OUTPUT / 'PianoCamera')
    spec = json.loads((OUTPUT / 'PianoCamera/PianoCamera.json').read_text())
    spec.pop('SPDX-License-Identifier', None)
    (OUTPUT / 'PianoCamera.json').write_text(json.dumps(spec, indent=2) + '\n')
    shutil.copyfile(DRIVERS / 'soc/camera/PianoCamera.json.license', OUTPUT / 'PianoCamera.json.license')


def null_ethernet():
    # Upstream's built-in en0, with this tablet's address from the device tree (drivers/common/network).
    with tempfile.TemporaryDirectory(dir='/build') as tmp:
        stage = Path(tmp)
        archive = stage / 'network.tar'
        run('git', '-C', NATIVE, 'archive', '--output', archive, 'HEAD', 'package/PianoNullEthernet')
        with tarfile.open(archive) as files:
            files.extractall(stage, filter='data')
        run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', stage,
            '-i', DRIVERS / 'common/network/null-ethernet-address.patch')
        compile_driver('PianoNullEthernet', [stage / 'package/PianoNullEthernet/PianoNullEthernet.cpp'], [INCLUDE])


def thermal_driver():
    thermal = DRIVERS / 'soc/thermal'
    stage_common_headers()
    run(sys.executable, thermal / 'board-header.py', PROJECT / 'boards/erhai/board.toml', INCLUDE / 'ErhaiThermalConnectors.h')
    compile_driver('PianoThermal', [thermal / 'PianoThermal.cpp'], [INCLUDE], descriptor=thermal / 'PianoThermal.json')


def storage_group(persistent=False):
    platform_standin()
    storage_driver(persistent=persistent)
    compile_driver('NativeRamBlock', [DRIVERS / 'common/ramblock/NativeRamBlock.cpp'],
                   [INCLUDE, WORK / 'out/x12377/xnu-m/osfmk'], ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1'])
    # drivers/common, like the storage drivers: the same stamp (tools/build storage_version) covers it.
    null_ethernet()
    compile_driver('SoftwareAES', [PACKAGE / 'SoftwareAES/NativeAES.cpp'])
    run(sys.executable, DRIVERS / 'common/boot-mailbox/compile.py')


def run_group(name):
    if name == 'storage-ro':
        storage_group(persistent=False)
    elif name == 'storage-rw':
        storage_group(persistent=True)
    elif name == 'backlight':
        backlight()
    elif name == 'touch':
        touch_driver()
    elif name == 'input':
        input_driver()
    elif name == 'usb':
        usb_driver()
    elif name == 'gpu':
        graphics()
    elif name == 'thermal':
        thermal_driver()
    elif name == 'policy':
        policy_driver()
    elif name == 'video':
        video_driver()
    elif name == 'sensors':
        sensors_driver()
    elif name == 'bluetooth':
        bluetooth_driver()
    elif name in ('torch', 'dp', 'camera'):
        extra_driver(name)
    else:
        raise ValueError(f'Unknown driver group: {name}')


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == '--groups':
        sdk_headers()
        for group in sys.argv[2].split(','):
            if group:
                run_group(group)
    elif sys.argv[1:] == ['--prepare-only']:
        sdk_headers()
        display_abi()
    else:
        sys.exit('Usage: drivers.py --prepare-only | --groups GROUP[,GROUP...]')
