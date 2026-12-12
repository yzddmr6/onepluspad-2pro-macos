#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build Mesa's arm64e Darwin Turnip driver against the native SM8750 IOKit ABI."""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib

ROOT = Path('/build/turnip')
LLVM = Path('/usr/lib/llvm-21/bin')
LINKER = '/project/tools/build-support/darwin-ld'
BOARD = Path('/project/boards/erhai/board.toml')
BUILD = ROOT / 'compile'

# Matches tu_builtin_cache.cc: the source id is followed by the GPU/compiler identity.
# Mesa's blob_write_uint64 aligns the chip ID (offset 88) and trap base (offset 136).
BUILTIN_PACK_MAGIC = b'TUBUILT1'
BUILTIN_PACK_VERSION = 1
BUILTIN_PACK_RECORDS = 23  # Statically checked against GLOBAL_SH_COUNT + 2 in tu_builtin_cache.cc.
BUILTIN_PACK_IDENTITY_BYTES = 144
BUILTIN_PACK_DIGEST_BYTES = 32
BUILTIN_PACK_MAX_BYTES = 4 << 20
BUILTIN_VARIANT_MAX_BYTES = 256 << 10


def builtin_source_id(build_id, cross_text, options, sdk):
    """Exact 64-hex identity binding a Turnip builtin shader pack to this compiler/options build."""
    clang_version = subprocess.check_output([LLVM / 'clang', '--version'])
    sdk_settings = (sdk / 'SDKSettings.json').read_bytes()
    image = os.environ['TU_BUILTIN_IMAGE_ID']
    payload = '\0'.join([build_id, cross_text, ' '.join(options), image]).encode()
    state = hashlib.sha256(payload)
    state.update(hashlib.sha256(clang_version).digest())
    state.update(hashlib.sha256(sdk_settings).digest())
    for header in sorted((ROOT / 'abi').glob('*.h')):
        state.update(header.name.encode() + b'\0' + hashlib.sha256(header.read_bytes()).digest())
    return state.hexdigest()


def blake3(data):
    """Return the standard 32-byte unkeyed BLAKE3 digest."""
    iv = (0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
          0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19)
    permutation = (2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8)
    chunk_start, chunk_end, parent, root = 1, 2, 4, 8
    block_size, chunk_size = 64, 1024
    mask = 0xFFFFFFFF

    def rotr(word, bits):
        return (word >> bits) | ((word << (32 - bits)) & mask)

    def compress(cv, words, counter, length, flags):
        state = [*cv, *iv[:4], counter & mask, counter >> 32, length, flags]

        def mix(a, b, c, d, x, y):
            state[a] = (state[a] + state[b] + x) & mask
            state[d] = rotr(state[d] ^ state[a], 16)
            state[c] = (state[c] + state[d]) & mask
            state[b] = rotr(state[b] ^ state[c], 12)
            state[a] = (state[a] + state[b] + y) & mask
            state[d] = rotr(state[d] ^ state[a], 8)
            state[c] = (state[c] + state[d]) & mask
            state[b] = rotr(state[b] ^ state[c], 7)

        for _ in range(7):
            mix(0, 4, 8, 12, words[0], words[1])
            mix(1, 5, 9, 13, words[2], words[3])
            mix(2, 6, 10, 14, words[4], words[5])
            mix(3, 7, 11, 15, words[6], words[7])
            mix(0, 5, 10, 15, words[8], words[9])
            mix(1, 6, 11, 12, words[10], words[11])
            mix(2, 7, 8, 13, words[12], words[13])
            mix(3, 4, 9, 14, words[14], words[15])
            words = tuple(words[i] for i in permutation)
        return tuple(state[i] ^ state[i + 8] for i in range(8))

    def subtree(first, chunks, root_flag=0):
        if chunks > 1:
            # The left subtree is the largest power of two strictly below chunks.
            left = 1 << ((chunks - 1).bit_length() - 1)
            words = subtree(first, left) + subtree(first + left, chunks - left)
            return compress(iv, words, 0, block_size, parent | root_flag)

        start = first * chunk_size
        chunk = data[start:start + chunk_size]
        last = max(0, (len(chunk) - 1) // block_size) * block_size
        cv = iv
        for offset in range(0, last + 1, block_size):
            block = chunk[offset:offset + block_size]
            words = struct.unpack('<16I', block.ljust(block_size, b'\0'))
            flags = chunk_start if offset == 0 else 0
            if offset == last:
                flags |= chunk_end | root_flag
            cv = compress(cv, words, first, len(block), flags)
        return cv

    chunks = max(1, (len(data) + chunk_size - 1) // chunk_size)
    return struct.pack('<8I', *subtree(0, chunks, root))


def generate_builtin_pack_header(pack, source_id, header_path):
    """Validate the complete TUBUILT1 record stream before writing the C array."""
    end = len(pack) - BUILTIN_PACK_DIGEST_BYTES
    if end < BUILTIN_PACK_IDENTITY_BYTES or len(pack) > BUILTIN_PACK_MAX_BYTES:
        raise ValueError(f'TU_BUILTIN_PACK: invalid size {len(pack)} bytes')
    if pack[:8] != BUILTIN_PACK_MAGIC:
        raise ValueError(f'TU_BUILTIN_PACK: missing {BUILTIN_PACK_MAGIC!r} magic')
    version, count = struct.unpack_from('<II', pack, 8)
    if version != BUILTIN_PACK_VERSION:
        raise ValueError(f'TU_BUILTIN_PACK: unsupported version {version}')
    pack_id = pack[16:80]
    if any(c not in b'0123456789abcdef' for c in pack_id):
        raise ValueError('TU_BUILTIN_PACK: invalid source ID')
    current = pack_id == source_id.encode('ascii')
    if not count or (current and count != BUILTIN_PACK_RECORDS):
        raise ValueError(f'TU_BUILTIN_PACK: expected {BUILTIN_PACK_RECORDS} variants, got {count}')
    if any(pack[84:88]) or any(pack[132:136]):
        raise ValueError('TU_BUILTIN_PACK: invalid identity padding')
    offset = BUILTIN_PACK_IDENTITY_BYTES
    for index in range(count):
        aligned = (offset + 3) & ~3
        if aligned + 8 > end or any(pack[offset:aligned]):
            raise ValueError(f'TU_BUILTIN_PACK: invalid record header for variant {index}')
        record_index, length = struct.unpack_from('<II', pack, aligned)
        offset = aligned + 8 + length
        if record_index != index or not 0 < length <= BUILTIN_VARIANT_MAX_BYTES or offset > end:
            raise ValueError(f'TU_BUILTIN_PACK: invalid record for variant {index}')
    if offset != end:
        raise ValueError('TU_BUILTIN_PACK: bytes after final variant')
    if blake3(pack[:end]) != pack[end:]:
        raise ValueError('TU_BUILTIN_PACK: BLAKE3 digest mismatch')
    if not current:
        print(f'TU_BUILTIN_PACK: source ID mismatch (expected {source_id[:12]}, got {pack_id[:12].decode("ascii")}); '
              'using the shader compiler', file=sys.stderr)
        return ''
    rows = ''.join(','.join(f'0x{b:02x}' for b in pack[i:i + 16]) + ',\n' for i in range(0, len(pack), 16))
    with tempfile.TemporaryDirectory(dir=header_path.parent) as tmp:
        header = Path(tmp) / header_path.name
        header.write_text('static const unsigned char tu_builtin_pack_bytes[] = {\n' + rows + '};\n')
        header.replace(header_path)
    return str(header_path)


def read_builtin_pack():
    path = os.environ.get('TU_BUILTIN_PACK')
    if not path:
        return None
    with Path(path).open('rb') as stream:
        return stream.read(BUILTIN_PACK_MAX_BYTES + 1)


def main():
    sdk = Path(os.environ['MACOS_SDK'])
    flags = ['-target', 'arm64e-apple-macos14.0', '-isysroot', str(sdk), '-fstack-protector-strong']
    # The BO cache budgets count full-screen surfaces of this board's panel (userland/turnip/patches/0039).
    width, height = tomllib.loads(BOARD.read_text())['display']['panel']['active']
    flags.append(f'-DTU_DARWIN_SURFACE_BYTES={width * height * 4}ull')
    cross = ROOT / 'darwin.cross'
    cross_text = ("[binaries]\n" +
                  ''.join(f"{key} = ['/usr/bin/ccache', '{LLVM / tool}']\n" for key, tool in
                          [('c', 'clang'), ('cpp', 'clang++'), ('objc', 'clang')]) +
                  f"ar = '{LLVM / 'llvm-ar'}'\n" +
                  "pkg-config = '/usr/bin/false'\n[host_machine]\nsystem='darwin'\ncpu_family='aarch64'\n"
                  "cpu='arm64'\nendian='little'\n[properties]\nneeds_exe_wrapper=true\n[built-in options]\n" +
                  ''.join(f'{key}_args = {flags!r}\n{key}_link_args = {flags + ["--ld-path=" + LINKER]!r}\n'
                          for key in ('c', 'cpp', 'objc')))
    cross.write_text(cross_text)
    base_options = ('gallium-drivers= vulkan-drivers=freedreno freedreno-kmds=darwin platforms=macos glx=disabled '
                    'egl=disabled gbm=disabled opengl=false gles1=disabled gles2=disabled llvm=disabled '
                    'shared-glapi=disabled xmlconfig=disabled shader-cache=disabled tools= build-tests=false '
                    'video-codecs= vulkan-layers= libunwind=disabled lmsensors=disabled valgrind=disabled '
                    'expat=disabled zstd=disabled buildtype=release b_ndebug=true').split()
    build_id = (ROOT / 'build-id').read_text().strip()
    source_id = builtin_source_id(build_id, cross_text, base_options, sdk)

    # tools/build supplies the same immutable bytes used for the product key, named by their SHA-256.
    path = (Path(sys.argv[1].removeprefix('--builtin-pack='))
            if len(sys.argv) == 2 and sys.argv[1].startswith('--builtin-pack=') else None)
    pack = None
    if path is not None:
        with path.open('rb') as stream:
            pack = stream.read(BUILTIN_PACK_MAX_BYTES + 1)
    pack_header = ''
    if pack is not None:
        pack_sha = hashlib.sha256(pack).hexdigest()
        header_path = ROOT / f'tu_builtin_pack.{pack_sha}.generated.h'
        try:
            if path.name != f'builtin-pack.{pack_sha}.bin':
                raise ValueError('TU_BUILTIN_PACK: staged pack does not match its SHA-256 name')
            pack_header = generate_builtin_pack_header(pack, source_id, header_path)
        except ValueError as error:
            print(f'{error}; using the shader compiler', file=sys.stderr)

    options = [*base_options, f'tu-builtin-pack-header={pack_header}']
    setup_key = hashlib.sha256(f'{source_id}\0{pack_header}'.encode()).hexdigest()
    setup_stamp = BUILD / '.setup.sha256'
    if not (BUILD / 'build.ninja').exists() or not setup_stamp.is_file() or setup_stamp.read_text() != setup_key:
        shutil.rmtree(BUILD, ignore_errors=True)
        subprocess.run(['meson', 'setup', '--wrap-mode=nodownload', BUILD, ROOT / 'mesa', '--cross-file', cross,
                        *['-D' + o for o in options], '-Dtu-darwin-abi-dir=' + str(ROOT / 'abi'),
                        '-Dtu-builtin-source-id=' + source_id, '-Dtu-build-id=' + build_id],
                       check=True)
        setup_stamp.write_text(setup_key)
    else:
        subprocess.run(['meson', 'configure', BUILD, '-Dtu-build-id=' + build_id], check=True)
    product = Path('src/freedreno/vulkan/libvulkan_freedreno.dylib')
    subprocess.run(['ninja', '-C', BUILD, '-j' + os.environ.get('JOBS', '8'), product], check=True)
    result = ROOT / product.name
    shutil.copyfile(BUILD / product, result)
    subprocess.run([sys.executable, ROOT / 'builder/scripts/macho-weak-self-binds-dyldinfo.py', result], check=True)
    (ROOT / 'tu-builtin-source-id').write_text(source_id + '\n')
    print(result)


if __name__ == '__main__':
    main()
