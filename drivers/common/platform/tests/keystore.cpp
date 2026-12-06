// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <initializer_list>
#include <map>
#include "../KeyStoreStandIn.cpp"

namespace {
constexpr const char *kExpectedBlob =
    "deae15d1873f2b1701e41805bedb2770e9dabc838fde699ff49c8b5f74731fc54a32da1825f165deb081fc2b4ecaf1a0";
constexpr const char *kExpectedUuid = "1ed1f7c957a7fdc4b189dcc76e3b706f";

std::string hex(const uint8_t *p, size_t n)
{
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < n; ++i) {
        out += kDigits[p[i] >> 4];
        out += kDigits[p[i] & 15];
    }
    return out;
}

bool decodeDerState(const uint8_t *p, size_t n, std::map<std::string, int64_t> &out)
{
    size_t i = 0;
    auto readLen = [&](size_t &l) {
        if (i >= n)
            return false;
        uint8_t b = p[i++];
        if (b < 0x80) { l = b; return true; }
        if (b != 0x81 || i >= n)
            return false;
        l = p[i++];
        return true;
    };
    size_t total = 0;
    if (n < 2 || p[i++] != 0x31 || !readLen(total) || i + total != n)
        return false;
    while (i < n) {
        size_t sl = 0, kl = 0, il = 0;
        if (p[i++] != 0x30 || !readLen(sl) || i + sl > n)
            return false;
        size_t end = i + sl;
        if (p[i++] != 0x0c || !readLen(kl) || i + kl > end)
            return false;
        std::string key(reinterpret_cast<const char *>(p + i), kl);
        i += kl;
        if (p[i++] != 0x02 || !readLen(il) || i + il != end || il == 0 || il > 8)
            return false;
        int64_t v = static_cast<int8_t>(p[i]);
        for (size_t k = 1; k < il; ++k)
            v = (v << 8) | p[i + k];
        i = end;
        out[key] = v;
    }
    return true;
}
}  // namespace

int main()
{
    auto *service = new AppleKeyStore;
    assert(service->start(nullptr) && service->publications == 1);

    MockTask apfsOrRoot{true, {}};
    MockTask loginwindowRoot{true, {"com.apple.keystore.console", "com.apple.keystore.stash.access"}};
    MockTask loginwindowSession{false, {"com.apple.keystore.console", "com.apple.keystore.stash.access"}};
    MockTask keybagd{true, {"com.apple.keystore.filevault", "com.apple.keystore.stash.access"}};
    MockTask opendirectoryd{true, {"com.apple.keystore.filevault", "com.apple.keystore.domain.select"}};
    MockTask userSecd{false, {"com.apple.keystore.access-keychain-keys"}};
    MockTask sharingd{false, {"com.apple.private.airdrop.client", "com.apple.keystore.device"}};
    MockTask rapportd{false, {"com.apple.sharing.airdrop.service", "com.apple.bluetooth.system"}};
    MockTask shareSheetUI{false, {}};
    MockTask bluetoothd{true, {"com.apple.BluetoothServices"}};
    MockTask systemSecd{true, {"com.apple.keystore.access-keychain-keys"}};

    // Closed boundary: loginwindow (root or UID 501), opendirectoryd, keybagd, and unentitled root (APFS) stay denied.
    for (MockTask *caller : {&apfsOrRoot, &loginwindowRoot, &loginwindowSession, &keybagd, &opendirectoryd}) {
        IOUserClient *out = reinterpret_cast<IOUserClient *>(1);
        assert(service->newUserClient(caller, caller, 0, nullptr, &out) == kIOReturnNotReady && !out);
        out = reinterpret_cast<IOUserClient *>(1);
        assert(service->newUserClient(caller, caller, 0, &out) == kIOReturnNotReady && !out);
    }

    // Non-root session services and UI (sharingd, rapportd, ShareSheetUI) can query FirstUnlock state, never wrap/unwrap.
    for (MockTask *caller : {&sharingd, &rapportd, &shareSheetUI}) {
        IOUserClient *c = nullptr;
        assert(service->newUserClient(caller, caller, 0, nullptr, &c) == kIOReturnSuccess && c);
        uint64_t bag0 = 0, outScalar = 0;
        IOExternalMethodArguments lockArgs{&bag0, 1, &outScalar, 1};
        assert(c->externalMethod(7, &lockArgs) == kIOReturnSuccess && outScalar == 4);
        uint64_t wrapIn[2] = {0, 7}, wrapOut = 0;
        uint8_t key[16]{1}, blob[32]{};
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, key, sizeof(key)};
        assert(c->externalMethod(10, &w) == kIOReturnNotPermitted);
        assert(c->clientClose() == kIOReturnSuccess && c->terminated);
        c->release();
    }

    // Session secd (non-root + access-keychain-keys) can wrap/unwrap system bag (-3/0) and stays blocked on user bags.
    {
        IOUserClient *c = nullptr;
        assert(service->newUserClient(&userSecd, &userSecd, 0, nullptr, &c) == kIOReturnSuccess && c);
        uint64_t userBag = static_cast<uint64_t>(static_cast<int64_t>(-2)), outScalar = 0;
        IOExternalMethodArguments badLock{&userBag, 1, &outScalar, 1};
        assert(c->externalMethod(7, &badLock) == kAksError);
        assert(c->clientClose() == kIOReturnSuccess && c->terminated);
        c->release();
    }
    assert(service->newUserClient(nullptr, &systemSecd, 0, nullptr, nullptr) == kIOReturnNotReady);

    // bluetoothd (root + BluetoothServices) can query device lock state, never wrap/unwrap keys or user bags.
    IOUserClient *btClient = nullptr;
    assert(service->newUserClient(&bluetoothd, &bluetoothd, 0, nullptr, &btClient) == kIOReturnSuccess && btClient);
    for (uint64_t bag : {uint64_t(0), static_cast<uint64_t>(static_cast<uint32_t>(-3)),
                         static_cast<uint64_t>(static_cast<int64_t>(-3))}) {
        uint64_t outScalar = 0;
        IOExternalMethodArguments lockArgs{&bag, 1, &outScalar, 1};
        assert(btClient->externalMethod(7, &lockArgs) == kIOReturnSuccess && outScalar == 4);
    }
    for (int64_t badBag : {int64_t(-2), int64_t(-501), int64_t(1)}) {
        uint64_t raw = static_cast<uint64_t>(badBag), outScalar = 0;
        IOExternalMethodArguments lockArgs{&raw, 1, &outScalar, 1};
        assert(btClient->externalMethod(7, &lockArgs) == kAksError);
    }
    {
        uint64_t wrapIn[2] = {0, 7}, wrapOut = 0;
        uint8_t key[16]{1}, blob[32]{};
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, key, sizeof(key)};
        assert(btClient->externalMethod(10, &w) == kIOReturnNotPermitted);
        IOExternalMethodArguments u{wrapIn, 2, nullptr, 0, key, sizeof(key), nullptr, 0, blob, 24};
        assert(btClient->externalMethod(11, &u) == kIOReturnNotPermitted);
    }
    assert(btClient->clientClose() == kIOReturnSuccess && btClient->terminated);
    btClient->release();

    // System secd (root + access-keychain-keys): system keybag works; user bags & non-system selectors return kAksError.
    IOUserClient *secd = nullptr;
    assert(service->newUserClient(&systemSecd, &systemSecd, 0, nullptr, &secd) == kIOReturnSuccess && secd);
    assert(secd->externalMethod(7, nullptr) == kAksError);

    for (uint32_t sel : {0u, 4u, 5u, 9u, 12u, 13u, 26u, 27u, 55u, 101u, 102u, 160u}) {
        IOExternalMethodArguments h{};
        assert(secd->externalMethod(sel, &h) == kIOReturnSuccess);
    }
    uint64_t sysOut = 99, devBag = static_cast<uint64_t>(static_cast<int64_t>(-3));
    uint64_t userBag = static_cast<uint64_t>(static_cast<int64_t>(-2));
    IOExternalMethodArguments getSys{&devBag, 1, &sysOut, 1};
    assert(secd->externalMethod(14, &getSys) == kIOReturnSuccess && sysOut == 0);
    IOExternalMethodArguments badSys{&userBag, 1, &sysOut, 1};
    assert(secd->externalMethod(14, &badSys) == kAksError);
    IOExternalMethodArguments badCache{&userBag, 1};
    assert(secd->externalMethod(160, &badCache) == kAksError);

    uint8_t stateBuf[256]{};
    for (uint32_t sel : {17u, 35u}) {
        uint64_t bag0 = 0;
        IOExternalMethodArguments s{&bag0, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &s) == kIOReturnSuccess);
        std::map<std::string, int64_t> decoded;
        assert(decodeDerState(stateBuf, s.structureOutputSize, decoded));
        assert(decoded.size() == 10 && decoded["sls"] == 0 && decoded["ss"] == 4 && decoded["bh"] == 0);

        IOMemoryDescriptor desc;
        IOExternalMethodArguments d{&bag0, 1, nullptr, 0, nullptr, 0, &desc, 0};
        assert(secd->externalMethod(sel, &d) == kIOReturnSuccess && d.structureOutputDescriptorSize == s.structureOutputSize);
        assert(desc.prepared == 1 && desc.completed == 1);

        IOExternalMethodArguments uState{&userBag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &uState) == kAksError);
    }

    // Missing or all-zero unique-chip-id refuses key derivation with kAksError.
    gChosenChipId.data.assign(8, 0);
    uint64_t wrapIn[2] = {0, 7}, wrapOut = 0;
    uint8_t plain40[40], blob[64]{}, back[64]{};
    for (size_t i = 0; i < sizeof(plain40); ++i)
        plain40[i] = static_cast<uint8_t>(i);
    {
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, plain40, sizeof(plain40)};
        assert(secd->externalMethod(10, &w) == kAksError);
    }

    // Upstream 58e5461 format compatibility + identity binding + tamper rejection.
    gChosenChipId.data = {1, 2, 3, 4, 5, 6, 7, 8};
    {
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, plain40, sizeof(plain40)};
        assert(secd->externalMethod(10, &w) == kIOReturnSuccess && w.structureOutputSize == 48 && wrapOut == 7);
        assert(hex(blob, 48) == kExpectedBlob);

        IOExternalMethodArguments u{wrapIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
        assert(secd->externalMethod(11, &u) == kIOReturnSuccess && u.structureOutputSize == 40);
        assert(std::memcmp(back, plain40, 40) == 0);

        for (size_t pos : {size_t(0), size_t(7), size_t(8), size_t(47)}) {
            blob[pos] ^= 1;
            IOExternalMethodArguments bad{wrapIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
            assert(secd->externalMethod(11, &bad) == kAksError);
            blob[pos] ^= 1;
        }

        // Changing /chosen/unique-chip-id invalidates previously wrapped blobs.
        gChosenChipId.data[0] = 9;
        IOExternalMethodArguments wrongId{wrapIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
        assert(secd->externalMethod(11, &wrongId) == kAksError);
        gChosenChipId.data[0] = 1;

        uint8_t uuid[16]{};
        uint64_t bag0 = 0;
        IOExternalMethodArguments idArgs{&bag0, 1, nullptr, 0, uuid, sizeof(uuid)};
        assert(secd->externalMethod(23, &idArgs) == kIOReturnSuccess && hex(uuid, 16) == kExpectedUuid);

        uint64_t genOut = 9;
        IOExternalMethodArguments genArgs{wrapIn, 2, &genOut, 1};
        assert(secd->externalMethod(40, &genArgs) == kIOReturnSuccess && genOut == 0);
    }

    // Round-trip boundary lengths (1, 33, 256) and reject user bags & non-system selectors with kAksError.
    uint8_t large[257]{}, wrapped[300]{}, recovered[300]{};
    for (size_t n : {size_t(1), size_t(33), size_t(256)}) {
        for (size_t i = 0; i < n; ++i)
            large[i] = static_cast<uint8_t>(i * 5 + 1);
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, wrapped, sizeof(wrapped), nullptr, 0, large, static_cast<uint32_t>(n)};
        assert(secd->externalMethod(10, &w) == kIOReturnSuccess && w.structureOutputSize == n + 8);
        IOExternalMethodArguments u{wrapIn, 2, nullptr, 0, recovered, sizeof(recovered), nullptr, 0, wrapped, w.structureOutputSize};
        assert(secd->externalMethod(11, &u) == kIOReturnSuccess && u.structureOutputSize == n);
        assert(std::memcmp(recovered, large, n) == 0);
    }
    for (int64_t badBag : {int64_t(-2), int64_t(-501), int64_t(1)}) {
        uint64_t userWrap[2] = {static_cast<uint64_t>(badBag), 7}, genOut = 0;
        IOExternalMethodArguments w{userWrap, 2, &wrapOut, 1, wrapped, sizeof(wrapped), nullptr, 0, plain40, sizeof(plain40)};
        assert(secd->externalMethod(10, &w) == kAksError);
        IOExternalMethodArguments u{userWrap, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
        assert(secd->externalMethod(11, &u) == kAksError);
        IOExternalMethodArguments idArgs{&userWrap[0], 1, nullptr, 0, back, 16};
        assert(secd->externalMethod(23, &idArgs) == kAksError);
        IOExternalMethodArguments genArgs{userWrap, 2, &genOut, 1};
        assert(secd->externalMethod(40, &genArgs) == kAksError);
    }
    for (uint32_t sel : {1u, 2u, 3u, 6u, 8u, 15u, 16u, 18u, 31u, 36u, 43u, 73u, 74u, 78u, 142u, 1000u}) {
        IOExternalMethodArguments x{wrapIn, 2, &wrapOut, 1, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &x) == kAksError);
    }

    secd->release();
    service->release();
    return 0;
}
