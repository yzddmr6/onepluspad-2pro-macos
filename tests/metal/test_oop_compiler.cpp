// SPDX-License-Identifier: MIT
#include "OopCompilerHelpers.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

static void testStripModulesCachePath(void)
{
    const std::string unquoted =
        "--driver-mode=metal -x metal -std=metal3.1 -fmodules-cache-path=/tmp/m2v-msl -DFOO=1";
    assert(nbStripModulesCachePath(unquoted) ==
           "--driver-mode=metal -x metal -std=metal3.1 -DFOO=1");

    const std::string quoted =
        "--driver-mode=metal \"-fmodules-cache-path=/tmp/my dir/m2v-msl\" -Os";
    assert(nbStripModulesCachePath(quoted) == "--driver-mode=metal -Os");

    const std::string onlyFlag = "-fmodules-cache-path=/var/folders/x/m2v-msl";
    assert(nbStripModulesCachePath(onlyFlag).empty());

    const std::string unchanged = "--driver-mode=metal -x metal -ffast-math";
    assert(nbStripModulesCachePath(unchanged) == unchanged);
}

static void testCompilerConnectionIdBounds(void)
{
    for (pid_t pid = 0; pid <= 1000; pid += 17) {
        for (uint64_t gen = 1; gen <= 130; ++gen) {
            const uint64_t id = nbCompilerConnectionId(pid, gen);
            assert(id < 64u);
        }
    }
    assert(nbCompilerConnectionId(64, 1) == 0u);
    assert(nbCompilerConnectionId(64, 65) == 0u);
    assert(nbCompilerConnectionId(63, 1) == 63u);
    assert(nbCompilerConnectionId(63, 2) == 0u);
}

static void testExtractCompilerVersion(void)
{
    const char table[] =
        "unrelated\0"
        "/System/Library/PrivateFrameworks/MTLCompiler.framework/Versions/invalid/MTLCompiler\0"
        "/System/Library/PrivateFrameworks/MTLCompiler.framework/Versions/32023/Other\0"
        "/System/Library/PrivateFrameworks/MTLCompiler.framework/Versions/32024/MTLCompiler\0";
    assert(nbExtractCompilerVersionFromCString(table, sizeof(table)) == 32024ul);

    const char missing[] = "foo\0bar\0";
    assert(nbExtractCompilerVersionFromCString(missing, sizeof(missing)) == 0ul);
    assert(nbExtractCompilerVersionFromCString(nullptr, 0) == 0ul);
}

static void testParseCompilerReply(void)
{
    uint32_t header = 0, warning = 0;
    uint8_t small[15] = {};
    assert(!nbParseCompilerReply(small, sizeof(small), &header, &warning));
    assert(!nbParseCompilerReply(nullptr, 32, &header, &warning));

    // Valid: 16-byte header + 5-byte warning + 4-byte metallib = 25 bytes.
    std::vector<uint8_t> valid(25, 0);
    const uint32_t h = 16, w = 5;
    memcpy(valid.data() + 8, &h, 4);
    memcpy(valid.data() + 12, &w, 4);
    assert(nbParseCompilerReply(valid.data(), valid.size(), &header, &warning));
    assert(header == 16 && warning == 5);

    // Overflow: header + warning > length, including u32 wraparound.
    std::vector<uint8_t> overflow(32, 0);
    const uint32_t bigH = 0xfffffff0u, bigW = 32u;
    memcpy(overflow.data() + 8, &bigH, 4);
    memcpy(overflow.data() + 12, &bigW, 4);
    assert(!nbParseCompilerReply(overflow.data(), overflow.size(), &header, &warning));
}

struct TestMetallibEntry {
    const char *name;
    std::vector<uint8_t> bitcode;
    uint64_t overrideOffset = UINT64_MAX;
    uint64_t overrideSize = UINT64_MAX;
};

static std::vector<uint8_t> makeTestMetallib(const std::vector<TestMetallibEntry> &items)
{
    std::vector<uint8_t> list, bcSection;
    const uint32_t count = static_cast<uint32_t>(items.size());
    list.insert(list.end(), reinterpret_cast<const uint8_t *>(&count), reinterpret_cast<const uint8_t *>(&count) + 4);
    for (const TestMetallibEntry &item : items) {
        const uint64_t bcOff = (item.overrideOffset == UINT64_MAX) ? bcSection.size() : item.overrideOffset;
        const uint64_t mdsz = (item.overrideSize == UINT64_MAX) ? item.bitcode.size() : item.overrideSize;
        bcSection.insert(bcSection.end(), item.bitcode.begin(), item.bitcode.end());

        std::vector<uint8_t> entry(4, 0);
        auto appendTag = [&](const char tag[4], const void *data, uint16_t len) {
            entry.insert(entry.end(), tag, tag + 4);
            entry.insert(entry.end(), reinterpret_cast<const uint8_t *>(&len), reinterpret_cast<const uint8_t *>(&len) + 2);
            const uint8_t *p = static_cast<const uint8_t *>(data);
            entry.insert(entry.end(), p, p + len);
        };
        appendTag("NAME", item.name, static_cast<uint16_t>(strlen(item.name) + 1));
        appendTag("MDSZ", &mdsz, 8);
        const uint64_t offt[3] = {0, 0, bcOff};
        appendTag("OFFT", offt, 24);
        entry.insert(entry.end(), {'E', 'N', 'D', 'T'});
        const uint32_t entrySize = static_cast<uint32_t>(entry.size());
        memcpy(entry.data(), &entrySize, 4);
        list.insert(list.end(), entry.begin(), entry.end());
    }

    std::vector<uint8_t> mlib(88, 0);
    memcpy(mlib.data(), "MTLB", 4);
    const uint64_t listAt = 88;
    memcpy(mlib.data() + 24, &listAt, 8);
    mlib.insert(mlib.end(), list.begin(), list.end());
    const uint64_t bitcodeAt = mlib.size();
    const uint64_t bitcodeSize = bcSection.size();
    memcpy(mlib.data() + 72, &bitcodeAt, 8);
    memcpy(mlib.data() + 80, &bitcodeSize, 8);
    mlib.insert(mlib.end(), bcSection.begin(), bcSection.end());
    return mlib;
}

static void testExtractMetallibBitcode(void)
{
    const std::vector<uint8_t> p0 = {0x42, 0x43, 0xc0, 0xde, 0x01};
    const std::vector<uint8_t> p1 = {0x42, 0x43, 0xc0, 0xde, 0x11, 0x22, 0x33};
    const std::vector<uint8_t> multi = makeTestMetallib({{"first_fn", p0}, {"add_delta_3", p1}});
    const uint8_t *outBytes = nullptr;
    size_t outLength = 0;

    assert(nbExtractMetallibBitcode(multi.data(), multi.size(), "first_fn", &outBytes, &outLength));
    assert(outLength == p0.size() && memcmp(outBytes, p0.data(), p0.size()) == 0);
    assert(nbExtractMetallibBitcode(multi.data(), multi.size(), "add_delta_3", &outBytes, &outLength));
    assert(outLength == p1.size() && memcmp(outBytes, p1.data(), p1.size()) == 0);
    assert(!nbExtractMetallibBitcode(multi.data(), multi.size(), "other_fn", &outBytes, &outLength));

    // Truncated, bad magic, null inputs.
    assert(!nbExtractMetallibBitcode(nullptr, 128, "add_delta_3", &outBytes, &outLength));
    assert(!nbExtractMetallibBitcode(multi.data(), 87, "add_delta_3", &outBytes, &outLength));
    assert(!nbExtractMetallibBitcode(multi.data(), multi.size() - 1, "add_delta_3", &outBytes, &outLength));
    std::vector<uint8_t> badMagic = multi;
    badMagic[0] = 'X';
    assert(!nbExtractMetallibBitcode(badMagic.data(), badMagic.size(), "add_delta_3", &outBytes, &outLength));

    // Malformed OFFT / MDSZ overflow and zero-byte bitcode.
    const std::vector<uint8_t> badOff = makeTestMetallib({{"add_delta_3", p1, UINT64_MAX - 2, 4}});
    assert(!nbExtractMetallibBitcode(badOff.data(), badOff.size(), "add_delta_3", &outBytes, &outLength));
    const std::vector<uint8_t> badSz = makeTestMetallib({{"add_delta_3", p1, 0, p1.size() + 1}});
    assert(!nbExtractMetallibBitcode(badSz.data(), badSz.size(), "add_delta_3", &outBytes, &outLength));
    const std::vector<uint8_t> zeroSz = makeTestMetallib({{"add_delta_3", p1, 0, 0}});
    assert(!nbExtractMetallibBitcode(zeroSz.data(), zeroSz.size(), "add_delta_3", &outBytes, &outLength));
}

static void testResolveStitchedConstants(void)
{
    std::vector<NBCompilerFunctionConstant> resolved;
    std::string err;

    // Rename-only without constantValues: allowed iff function declares no constants.
    assert(nbResolveStitchedConstants({}, false, {}, &resolved, &err) && resolved.empty());
    assert(!nbResolveStitchedConstants({{"kOpt", 1, false}}, false, {}, &resolved, &err));
    assert(!nbResolveStitchedConstants({{"kReq", 0, true}}, false, {}, &resolved, &err));

    // Empty constantValues snapshot: optional allowed (0 entries), required rejected.
    assert(nbResolveStitchedConstants({{"kOpt", 1, false}}, true, {}, &resolved, &err) && resolved.empty());
    assert(!nbResolveStitchedConstants({{"kReq", 0, true}}, true, {}, &resolved, &err));

    // Indexed takes precedence over named; undeclared indexed constants (even 32B long4 or >u16 index) ignored; sorted by index.
    const float vIdx = 2.0f, vNamedShadow = 99.0f, vNamedOnly = 7.0f;
    NBFunctionConstantInput inIdx = {false, 5, "", 3, 4, {}};
    memcpy(inIdx.bytes, &vIdx, 4);
    NBFunctionConstantInput inNamedShadow = {true, 0, "kMul", 3, 4, {}};
    memcpy(inNamedShadow.bytes, &vNamedShadow, 4);
    NBFunctionConstantInput inNamedOnly = {true, 0, "kAdd", 3, 4, {}};
    memcpy(inNamedOnly.bytes, &vNamedOnly, 4);
    NBFunctionConstantInput inUnusedLong4 = {false, 99, "", 84, 32, {}};
    NBFunctionConstantInput inUnusedBigIdx = {false, 70000, "", 3, 4, {}};

    const std::vector<NBFunctionConstantDecl> decls = {{"kMul", 5, true}, {"kAdd", 2, true}, {"kOpt", 9, false}};
    assert(nbResolveStitchedConstants(decls, true, {inIdx, inNamedShadow, inNamedOnly, inUnusedLong4, inUnusedBigIdx}, &resolved, &err));
    assert(resolved.size() == 2);
    assert(resolved[0].index == 2 && resolved[0].dataType == 3 && resolved[0].length == 4);
    assert(resolved[1].index == 5 && resolved[1].dataType == 3 && resolved[1].length == 4);
    float gotAdd = 0.0f, gotMul = 0.0f;
    memcpy(&gotAdd, resolved[0].bytes, 4);
    memcpy(&gotMul, resolved[1].bytes, 4);
    assert(gotAdd == 7.0f && gotMul == 2.0f);

    // Declared constant > 16 bytes (long3, 24B) must be rejected cleanly.
    const NBFunctionConstantInput inUsedLong3 = {false, 5, "", 83, 24, {}};
    assert(!nbResolveStitchedConstants({{"kBig", 5, true}}, true, {inUsedLong3}, &resolved, &err));
}

static void testSerializeFunctionConstants(void)
{
    std::vector<uint8_t> buf;
    // Empty snapshot (0 constants -> 4-byte count=0).
    assert(nbSerializeFunctionConstants(nullptr, 0, &buf));
    assert(buf.size() == 4);
    uint32_t cnt = 99;
    memcpy(&cnt, buf.data(), 4);
    assert(cnt == 0);
    assert(!nbSerializeFunctionConstants(nullptr, 1, &buf));

    // Mixed scalar (bool, 1B) + vector (float4, 16B — exact max boundary).
    NBCompilerFunctionConstant items[2] = {};
    items[0].index = 0; items[0].dataType = 53; items[0].length = 1; items[0].bytes[0] = 1;
    const float vec4[4] = {1.5f, 2.5f, 3.5f, 4.5f};
    items[1].index = 7; items[1].dataType = 6; items[1].length = 16;
    memcpy(items[1].bytes, vec4, 16);
    assert(nbSerializeFunctionConstants(items, 2, &buf));
    assert(buf.size() == 4 + (2 + 1 + 1) + (2 + 1 + 16));
    memcpy(&cnt, buf.data(), 4);
    assert(cnt == 2);
    uint16_t idx0 = 0, idx1 = 0;
    memcpy(&idx0, buf.data() + 4, 2);
    assert(idx0 == 0 && buf[6] == 53 && buf[7] == 1);
    memcpy(&idx1, buf.data() + 8, 2);
    assert(idx1 == 7 && buf[10] == 6);
    float decoded[4] = {};
    memcpy(decoded, buf.data() + 11, 16);
    assert(decoded[0] == 1.5f && decoded[3] == 4.5f);

    // Reject 17B (>16B parseFunctionConstants limit) and 0B entries.
    NBCompilerFunctionConstant tooBig = {0, 83, 17, {}};
    assert(!nbSerializeFunctionConstants(&tooBig, 1, &buf));
    NBCompilerFunctionConstant zeroLen = {0, 3, 0, {}};
    assert(!nbSerializeFunctionConstants(&zeroLen, 1, &buf));
}

static void testBuildSpecializedFunctionRequest(void)
{
    const uint8_t bc[4] = {0x42, 0x43, 0xc0, 0xde};
    std::vector<uint8_t> cbuf;
    assert(nbSerializeFunctionConstants(nullptr, 0, &cbuf));

    // Renamed specialization.
    std::vector<uint8_t> req;
    assert(nbBuildSpecializedFunctionRequest("read_4xf", bc, sizeof(bc), cbuf.data(), cbuf.size(),
                                             "read_0_268435488__4xf", &req));
    assert(req.size() > 0x128);
    auto read32 = [&](size_t off) -> uint32_t {
        uint32_t v = 0;
        memcpy(&v, req.data() + off, 4);
        return v;
    };
    assert(read32(0xa0) == 0);   // loader=0 -> applyConstantValuesToArchive (0x223388830)
    // 0x02 bit 6 (insertFunctionInArchive, 0x223388870) and 0x05 bit 1 (compile-time stats, 0x2233888C0) stay 0.
    assert(req[0x02] == 0 && req[0x05] == 0);
    const uint32_t srcOff = read32(0x58);
    assert(strcmp(reinterpret_cast<const char *>(req.data() + srcOff), "read_4xf") == 0);
    const uint32_t bcOff = read32(0x60), bcLen = read32(0x64);
    assert(bcLen == sizeof(bc) && memcmp(req.data() + bcOff, bc, sizeof(bc)) == 0);
    const uint32_t cOff = read32(0x08), cLen = read32(0x0c);
    assert(cLen == cbuf.size() && memcmp(req.data() + cOff, cbuf.data(), cbuf.size()) == 0);
    const uint32_t specOff = read32(0xa8), specLen = read32(0xac);
    assert(specLen == strlen("read_0_268435488__4xf") + 1);
    assert(strcmp(reinterpret_cast<const char *>(req.data() + specOff), "read_0_268435488__4xf") == 0);

    // Same name (no rename): specializedName offset/length remain zero.
    assert(nbBuildSpecializedFunctionRequest("opt_fn", bc, sizeof(bc), cbuf.data(), cbuf.size(), "opt_fn", &req));
    assert(read32(0xa8) == 0 && read32(0xac) == 0);

    // Reject invalid inputs.
    assert(!nbBuildSpecializedFunctionRequest("", bc, sizeof(bc), cbuf.data(), cbuf.size(), nullptr, &req));
    assert(!nbBuildSpecializedFunctionRequest("f", bc, 0, cbuf.data(), cbuf.size(), nullptr, &req));
    assert(!nbBuildSpecializedFunctionRequest("f", bc, sizeof(bc), cbuf.data(), 3, nullptr, &req));
}

int main(void)
{
    testStripModulesCachePath();
    testCompilerConnectionIdBounds();
    testExtractCompilerVersion();
    testParseCompilerReply();
    testExtractMetallibBitcode();
    testResolveStitchedConstants();
    testSerializeFunctionConstants();
    testBuildSpecializedFunctionRequest();
    return 0;
}
