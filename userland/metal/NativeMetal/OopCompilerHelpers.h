// SPDX-License-Identifier: MIT
// Copyright (c) 2026, Leo Zhang.
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro 223b22cc (tooling/metal/turnip-a830/frontend/0021-frontend-oop-compiler-xpc.patch)
// Pure-C++ helpers for out-of-process MTLCompilerService XPC requests and reply parsing.
#pragma once

#include <algorithm>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <string>
#include <vector>

static inline std::string nbStripModulesCachePath(const std::string &arguments)
{
    std::string out;
    size_t i = 0;
    const size_t n = arguments.size();
    while (i < n) {
        while (i < n && arguments[i] == ' ')
            ++i;
        if (i >= n)
            break;
        const size_t start = i;
        bool inQuotes = false;
        while (i < n) {
            const char c = arguments[i];
            if (c == '\\' && i + 1 < n) {
                i += 2;
                continue;
            }
            if (c == '"')
                inQuotes = !inQuotes;
            else if (c == ' ' && !inQuotes)
                break;
            ++i;
        }
        const std::string token = arguments.substr(start, i - start);
        const bool isModuleCache =
            token.rfind("-fmodules-cache-path=", 0) == 0 ||
            token.rfind("\"-fmodules-cache-path=", 0) == 0;
        if (!isModuleCache) {
            if (!out.empty())
                out += ' ';
            out += token;
        }
    }
    return out;
}

// MTLCompilerService indexes a 64-slot connection table (0..63) and terminates on indices >= 64.
static inline uint64_t nbCompilerConnectionId(pid_t pid, uint64_t generation)
{
    const uint64_t seed = pid > 0 ? static_cast<uint64_t>(pid) % 64u : 0u;
    const uint64_t offset = generation > 0 ? (generation - 1u) : 0u;
    return (seed + offset) % 64u;
}

static inline unsigned long nbExtractCompilerVersionFromCString(const char *strings, size_t size)
{
    static const char kPrefix[] = "/System/Library/PrivateFrameworks/MTLCompiler.framework/Versions/";
    static const char kSuffix[] = "/MTLCompiler";
    const size_t prefixLen = sizeof(kPrefix) - 1;
    const size_t suffixLen = sizeof(kSuffix) - 1;
    if (!strings || size <= prefixLen + suffixLen)
        return 0;
    for (size_t at = 0; at + prefixLen < size;) {
        const char *text = strings + at;
        const size_t length = strnlen(text, size - at);
        if (length > prefixLen + suffixLen &&
            strncmp(text, kPrefix, prefixLen) == 0 &&
            strcmp(text + length - suffixLen, kSuffix) == 0) {
            const char *verStart = text + prefixLen;
            const char *verEnd = text + length - suffixLen;
            bool allDigits = (verEnd > verStart);
            for (const char *p = verStart; p < verEnd; ++p) {
                if (*p < '0' || *p > '9') {
                    allDigits = false;
                    break;
                }
            }
            if (allDigits) {
                char *end = nullptr;
                const unsigned long ver = strtoul(verStart, &end, 10);
                if (ver > 0 && end == verEnd)
                    return ver;
            }
        }
        if (at + length >= size)
            break;
        at += length + 1;
    }
    return 0;
}

// Reply buffer layout: u32 header size at offset 8, u32 warnings size at offset 12, then header + warnings + metallib.
static inline bool nbParseCompilerReply(const uint8_t *reply, size_t length, uint32_t *headerOut, uint32_t *warningOut)
{
    if (!reply || length < 16 || !headerOut || !warningOut)
        return false;
    uint32_t header = 0;
    uint32_t warning = 0;
    memcpy(&header, reply + 8, sizeof(header));
    memcpy(&warning, reply + 12, sizeof(warning));
    if (static_cast<uint64_t>(header) + static_cast<uint64_t>(warning) > length)
        return false;
    *headerOut = header;
    *warningOut = warning;
    return true;
}

// Extract a function's wrapped bitcode slice from an MTLB metallib (list offset at 24, bitcode section offset/size at 72/80).
static inline bool nbExtractMetallibBitcode(const uint8_t *file, size_t length, const char *wanted,
                                            const uint8_t **bytesOut, size_t *lengthOut)
{
    if (!file || !wanted || !*wanted || !bytesOut || !lengthOut || length < 88 || memcmp(file, "MTLB", 4) != 0)
        return false;
    uint64_t listAt = 0, bitcodeAt = 0, bitcodeSize = 0;
    memcpy(&listAt, file + 24, 8);
    memcpy(&bitcodeAt, file + 72, 8);
    memcpy(&bitcodeSize, file + 80, 8);
    if (listAt > length - 4 || bitcodeAt > length || bitcodeSize > length - bitcodeAt)
        return false;
    uint32_t count = 0;
    memcpy(&count, file + listAt, 4);
    for (size_t i = 0, at = static_cast<size_t>(listAt) + 4; i < count; ++i) {
        if (at > length - 4) return false;
        uint32_t size = 0;
        memcpy(&size, file + at, 4);
        if (size < 8 || size > length - at) return false;
        const size_t end = at + size;
        std::string name;
        uint64_t bytes = 0, offset = 0;
        bool sized = false, placed = false;
        for (size_t t = at + 4; t + 4 <= end && memcmp(file + t, "ENDT", 4) != 0;) {
            if (t + 6 > end) return false;
            uint16_t n = 0;
            memcpy(&n, file + t + 4, 2);
            const uint8_t *v = file + t + 6;
            if (n > end - (t + 6)) return false;
            if (memcmp(file + t, "NAME", 4) == 0)
                name.assign(reinterpret_cast<const char *>(v), strnlen(reinterpret_cast<const char *>(v), n));
            else if (memcmp(file + t, "MDSZ", 4) == 0 && n >= 8) { memcpy(&bytes, v, 8); sized = true; }
            else if (memcmp(file + t, "OFFT", 4) == 0 && n >= 24) { memcpy(&offset, v + 16, 8); placed = true; }
            t += 6 + n;
        }
        if (name == wanted) {
            if (!sized || !placed || !bytes || offset > bitcodeSize || bytes > bitcodeSize - offset) return false;
            *bytesOut = file + static_cast<size_t>(bitcodeAt) + static_cast<size_t>(offset);
            *lengthOut = static_cast<size_t>(bytes);
            return true;
        }
        at = end;
    }
    return false;
}

// MTLCompiler 32024 parseFunctionConstants (0x223382EA8: cmp x2, #0x11; b.hs abort) caps each value at 16 bytes.
static constexpr size_t kNBMaxFunctionConstantBytes = 16;

struct NBCompilerFunctionConstant {
    uint16_t index;
    uint8_t dataType;
    uint8_t length;
    uint8_t bytes[kNBMaxFunctionConstantBytes];
};

struct NBFunctionConstantDecl {
    std::string name;
    uint64_t index;
    bool required;
};

struct NBFunctionConstantInput {
    bool isNamed;
    uint64_t index;
    std::string name;
    uint64_t dataType;
    uint64_t length;
    uint8_t bytes[kNBMaxFunctionConstantBytes];
};

// Match Metal.framework MTLConstantStorage::serializedConstantDataForFunction (0x19410FC0C) & findConstantValue (0x19410FEFC):
// walk declared constants, prefer index over name, reject missing required or unspecialized declarations, sort by index.
static inline bool nbResolveStitchedConstants(const std::vector<NBFunctionConstantDecl> &decls, bool hasConstantValues,
                                              const std::vector<NBFunctionConstantInput> &inputs,
                                              std::vector<NBCompilerFunctionConstant> *out, std::string *errorOut)
{
    if (!out) return false;
    out->clear();
    if (!hasConstantValues) {
        if (!decls.empty()) {
            if (errorOut) *errorOut = "contains unresolved function constants";
            return false;
        }
        return true;
    }
    for (const NBFunctionConstantDecl &d : decls) {
        const NBFunctionConstantInput *match = nullptr;
        for (const NBFunctionConstantInput &in : inputs)
            if (!in.isNamed && in.index == d.index) { match = &in; break; }
        if (!match)
            for (const NBFunctionConstantInput &in : inputs)
                if (in.isNamed && in.name == d.name) { match = &in; break; }
        if (!match) {
            if (d.required) {
                if (errorOut) *errorOut = "is missing required function constant " + d.name;
                out->clear();
                return false;
            }
            continue;
        }
        if (d.index > UINT16_MAX || match->dataType > UINT8_MAX || match->length == 0 ||
            match->length > kNBMaxFunctionConstantBytes) {
            if (errorOut) *errorOut = "has unqualified function constant " + d.name + " for stitching";
            out->clear();
            return false;
        }
        NBCompilerFunctionConstant entry = {};
        entry.index = static_cast<uint16_t>(d.index);
        entry.dataType = static_cast<uint8_t>(match->dataType);
        entry.length = static_cast<uint8_t>(match->length);
        memcpy(entry.bytes, match->bytes, entry.length);
        bool dup = false;
        for (const NBCompilerFunctionConstant &e : *out) if (e.index == entry.index) { dup = true; break; }
        if (!dup) out->push_back(entry);
    }
    std::sort(out->begin(), out->end(), [](const NBCompilerFunctionConstant &a, const NBCompilerFunctionConstant &b) {
        return a.index < b.index;
    });
    return true;
}

// Binary table read by MTLCompiler 32024 parseFunctionConstants (0x223382DE0): u32 count, then (u16 index, u8 MTLDataType, value <= 16B).
static inline bool nbSerializeFunctionConstants(const NBCompilerFunctionConstant *constants, size_t count,
                                                std::vector<uint8_t> *out)
{
    if (!out || (count > 0 && !constants) || count > UINT32_MAX) return false;
    out->clear();
    const uint32_t count32 = static_cast<uint32_t>(count);
    out->insert(out->end(), reinterpret_cast<const uint8_t *>(&count32), reinterpret_cast<const uint8_t *>(&count32) + 4);
    for (size_t i = 0; i < count; ++i) {
        const NBCompilerFunctionConstant &c = constants[i];
        if (c.length == 0 || c.length > kNBMaxFunctionConstantBytes) { out->clear(); return false; }
        out->insert(out->end(), reinterpret_cast<const uint8_t *>(&c.index), reinterpret_cast<const uint8_t *>(&c.index) + 2);
        out->push_back(c.dataType);
        out->insert(out->end(), c.bytes, c.bytes + c.length);
    }
    return true;
}

// Request 15 (MTLCompiler 32024 buildSpecializedFunctionRequest 0x223388570): 0x128-byte MTLBuildBinariesRequestHeader
// (MTLCompilerFunctionRequest::serializedRequest 0x194111DB8). Offsets: 0x08/0x0c constants (0x223388778); 0x58 sourceName,
// 0x60/0x64 bitcode, 0xa8/0xac specializedName (getReadParametersFromRequest 0x2233821F8); 0xa0 loader=0 selects
// applyConstantValuesToArchive + 0x68-byte archive reply; 0x02 bit 6 (archive insert, 0x223388870) and 0x05 bit 1
// (compile-time stats, 0x2233888C0) remain 0 so the reply matches nbParseCompilerReply with no trailing stats.
static inline bool nbBuildSpecializedFunctionRequest(const char *sourceName, const uint8_t *bitcode, size_t bitcodeLength,
                                                     const uint8_t *constants, size_t constantsLength,
                                                     const char *specializedName, std::vector<uint8_t> *out)
{
    static constexpr size_t kHeaderSize = 0x128;
    if (!out || !sourceName || !*sourceName || !bitcode || bitcodeLength == 0 || !constants || constantsLength < 4)
        return false;
    const size_t srcLen = strlen(sourceName) + 1;
    const bool renamed = specializedName && *specializedName && strcmp(specializedName, sourceName) != 0;
    const size_t specLen = renamed ? (strlen(specializedName) + 1) : 0;
    if (srcLen > UINT32_MAX || bitcodeLength > UINT32_MAX || constantsLength > UINT32_MAX || specLen > UINT32_MAX)
        return false;
    const uint64_t total = static_cast<uint64_t>(kHeaderSize) + srcLen + bitcodeLength + constantsLength + specLen;
    if (total > UINT32_MAX) return false;
    out->assign(kHeaderSize, 0);
    out->reserve(static_cast<size_t>(total));
    auto append = [&](const void *data, size_t len) -> uint32_t {
        const uint32_t off = static_cast<uint32_t>(out->size());
        const uint8_t *p = static_cast<const uint8_t *>(data);
        out->insert(out->end(), p, p + len);
        return off;
    };
    auto put32 = [&](size_t off, uint32_t val) { memcpy(out->data() + off, &val, 4); };
    put32(0x58, append(sourceName, srcLen));
    put32(0x60, append(bitcode, bitcodeLength));
    put32(0x64, static_cast<uint32_t>(bitcodeLength));
    put32(0x08, append(constants, constantsLength));
    put32(0x0c, static_cast<uint32_t>(constantsLength));
    if (renamed) { put32(0xa8, append(specializedName, specLen)); put32(0xac, static_cast<uint32_t>(specLen)); }
    return true;
}
