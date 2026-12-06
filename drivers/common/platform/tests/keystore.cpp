// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <initializer_list>
#include <map>
#include <thread>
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
    MockTask userBt{false, {"com.apple.BluetoothServices"}};
    MockTask sessionApp{false, {}};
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
        IOExternalMethodArguments cr{nullptr, 0, &wrapOut, 1};
        assert(btClient->externalMethod(2, &cr) == kIOReturnNotPermitted);
        uint64_t sess = static_cast<uint64_t>(static_cast<int64_t>(-2));
        IOExternalMethodArguments cp{&sess, 1, nullptr, 0, blob, sizeof(blob)};
        assert(btClient->externalMethod(3, &cp) == kIOReturnNotPermitted);
        IOExternalMethodArguments ld{nullptr, 0, &wrapOut, 1, nullptr, 0, nullptr, 0, blob, sizeof(blob)};
        assert(btClient->externalMethod(6, &ld) == kIOReturnNotPermitted);
        IOExternalMethodArguments ul{&sess, 1};
        assert(btClient->externalMethod(12, &ul) == kIOReturnNotPermitted);
        assert(btClient->externalMethod(13, &ul) == kIOReturnNotPermitted);
    }
    assert(btClient->clientClose() == kIOReturnSuccess && btClient->terminated);
    btClient->release();

    // System secd (root + access-keychain-keys): system keybag works; unallocated/unknown handles return kAksError.
    gCallerUid = 0;
    IOUserClient *secd = nullptr;
    assert(service->newUserClient(&systemSecd, &systemSecd, 0, nullptr, &secd) == kIOReturnSuccess && secd);
    assert(secd->externalMethod(7, nullptr) == kAksError);

    for (uint32_t sel : {0u, 4u, 5u, 9u, 12u, 13u, 26u, 27u, 55u, 101u, 102u, 160u}) {
        IOExternalMethodArguments h{};
        assert(secd->externalMethod(sel, &h) == kIOReturnSuccess);
    }
    uint64_t sysOut = 99, devBag = static_cast<uint64_t>(static_cast<int64_t>(-3));
    uint64_t userBag = static_cast<uint64_t>(static_cast<int64_t>(-2));
    uint64_t invalidBag = 99;
    IOExternalMethodArguments getSys{&devBag, 1, &sysOut, 1};
    assert(secd->externalMethod(14, &getSys) == kIOReturnSuccess && sysOut == 0);
    IOExternalMethodArguments badSys{&userBag, 1, &sysOut, 1};
    assert(secd->externalMethod(14, &badSys) == kAksError);
    IOExternalMethodArguments badCache{&invalidBag, 1};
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

        IOExternalMethodArguments badState{&invalidBag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &badState) == kAksError);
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
    for (int64_t badBag : {int64_t(-1), int64_t(-4), int64_t(1), int64_t(99)}) {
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
    for (uint32_t sel : {1u, 8u, 15u, 16u, 18u, 31u, 36u, 43u, 73u, 74u, 78u, 142u, 1000u}) {
        IOExternalMethodArguments x{wrapIn, 2, &wrapOut, 1, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &x) == kAksError);
    }

    // Per-user Data Protection Keybag lifecycle (session secd UID 501 vs UID 502).
    gCallerUid = 501;
    IOUserClient *secd501 = nullptr;
    assert(service->newUserClient(&userSecd, &userSecd, 0, nullptr, &secd501) == kIOReturnSuccess && secd501);
    gCallerUid = 502;
    IOUserClient *secd502 = nullptr;
    assert(service->newUserClient(&userSecd, &userSecd, 0, nullptr, &secd502) == kIOReturnSuccess && secd502);

    // 1. Implicit session handle (-2) and per-UID handle (-501) share deterministic UUID and class keys.
    uint64_t hSess = static_cast<uint64_t>(static_cast<int64_t>(-2));
    uint64_t h501 = static_cast<uint64_t>(static_cast<int64_t>(-501));
    uint64_t h502 = static_cast<uint64_t>(static_cast<int64_t>(-502));
    uint8_t uuidSess[16]{}, uuid501[16]{}, uuid502[16]{};
    {
        IOExternalMethodArguments a{&hSess, 1, nullptr, 0, uuidSess, sizeof(uuidSess)};
        assert(secd501->externalMethod(23, &a) == kIOReturnSuccess && a.structureOutputSize == 16);
        IOExternalMethodArguments b{&h501, 1, nullptr, 0, uuid501, sizeof(uuid501)};
        assert(secd501->externalMethod(23, &b) == kIOReturnSuccess && std::memcmp(uuidSess, uuid501, 16) == 0);
        // Cross-UID isolation: UID 501 cannot access -502, and UID 502's -2 has a distinct UUID.
        IOExternalMethodArguments c{&h502, 1, nullptr, 0, uuid502, sizeof(uuid502)};
        assert(secd501->externalMethod(23, &c) == kAksError);
        IOExternalMethodArguments d{&hSess, 1, nullptr, 0, uuid502, sizeof(uuid502)};
        assert(secd502->externalMethod(23, &d) == kIOReturnSuccess && std::memcmp(uuidSess, uuid502, 16) != 0);
    }

    // 2. Class-key separation + isolation from system bag & other UIDs.
    uint8_t userCipher6[64]{}, userCipher7[64]{}, outPlain[64]{};
    uint64_t w501c6[2] = {hSess, 6}, w501c7[2] = {h501, 7}, w502c6[2] = {hSess, 6}, wSys6[2] = {0, 6};
    {
        IOExternalMethodArguments w6{w501c6, 2, &wrapOut, 1, userCipher6, sizeof(userCipher6), nullptr, 0, plain40, 40};
        assert(secd501->externalMethod(10, &w6) == kIOReturnSuccess && w6.structureOutputSize == 48 && wrapOut == 6);
        IOExternalMethodArguments w7{w501c7, 2, &wrapOut, 1, userCipher7, sizeof(userCipher7), nullptr, 0, plain40, 40};
        assert(secd501->externalMethod(10, &w7) == kIOReturnSuccess && w7.structureOutputSize == 48 && wrapOut == 7);
        assert(std::memcmp(userCipher6, userCipher7, 48) != 0);
        // Same UID (-501) unwraps class 6 cleanly; wrong class (7), system bag (0), and UID 502 all fail.
        uint64_t u501c6[2] = {h501, 6};
        IOExternalMethodArguments uOk{u501c6, 2, nullptr, 0, outPlain, sizeof(outPlain), nullptr, 0, userCipher6, 48};
        assert(secd501->externalMethod(11, &uOk) == kIOReturnSuccess && std::memcmp(outPlain, plain40, 40) == 0);
        IOExternalMethodArguments uWrongCls{w501c7, 2, nullptr, 0, outPlain, sizeof(outPlain), nullptr, 0, userCipher6, 48};
        assert(secd501->externalMethod(11, &uWrongCls) == kAksError);
        IOExternalMethodArguments uSys{wSys6, 2, nullptr, 0, outPlain, sizeof(outPlain), nullptr, 0, userCipher6, 48};
        assert(secd501->externalMethod(11, &uSys) == kAksError);
        IOExternalMethodArguments uOtherUid{w502c6, 2, nullptr, 0, outPlain, sizeof(outPlain), nullptr, 0, userCipher6, 48};
        assert(secd502->externalMethod(11, &uOtherUid) == kAksError);
    }

    // 3. Explicit lifecycle: create -> copyBagData (UKB1) -> wrap -> lock/unlock -> release -> cross-boot load.
    uint64_t createdHandle = 0;
    uint8_t ukbBlob[64]{}, dynCipher[64]{};
    {
        IOExternalMethodArguments cr{nullptr, 0, &createdHandle, 1, ukbBlob, sizeof(ukbBlob)};
        assert(secd501->externalMethod(2, &cr) == kIOReturnSuccess && createdHandle >= 1 && cr.structureOutputSize == 36);
        uint8_t copiedBlob[64]{};
        IOExternalMethodArguments cp{&createdHandle, 1, nullptr, 0, copiedBlob, sizeof(copiedBlob)};
        assert(secd501->externalMethod(3, &cp) == kIOReturnSuccess && cp.structureOutputSize == 36);
        assert(std::memcmp(ukbBlob, copiedBlob, 36) == 0);

        // Wrap under created handle, verify lock blocks wrap/unwrap, unlock restores it.
        uint64_t dw[2] = {createdHandle, 8};
        IOExternalMethodArguments w{dw, 2, &wrapOut, 1, dynCipher, sizeof(dynCipher), nullptr, 0, plain40, 40};
        assert(secd501->externalMethod(10, &w) == kIOReturnSuccess && w.structureOutputSize == 48);

        IOExternalMethodArguments lk{&createdHandle, 1};
        assert(secd501->externalMethod(13, &lk) == kIOReturnSuccess);
        uint64_t st = 0;
        IOExternalMethodArguments ls{&createdHandle, 1, &st, 1};
        assert(secd501->externalMethod(7, &ls) == kIOReturnSuccess && st == 1);
        IOExternalMethodArguments ds{&createdHandle, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd501->externalMethod(17, &ds) == kIOReturnSuccess);
        std::map<std::string, int64_t> dec;
        assert(decodeDerState(stateBuf, ds.structureOutputSize, dec) && dec["sls"] == 1 && dec["bh"] == int64_t(createdHandle));
        IOExternalMethodArguments uLocked{dw, 2, nullptr, 0, outPlain, sizeof(outPlain), nullptr, 0, dynCipher, 48};
        assert(secd501->externalMethod(11, &uLocked) == kAksError);

        // UID 502 cannot unlock, inspect, or release UID 501's dynamic handle.
        assert(secd502->externalMethod(12, &lk) == kAksError);
        assert(secd502->externalMethod(4, &lk) == kAksError);
        assert(secd502->externalMethod(7, &ls) == kAksError);

        assert(secd501->externalMethod(12, &lk) == kIOReturnSuccess);
        assert(secd501->externalMethod(7, &ls) == kIOReturnSuccess && st == 4);
        assert(secd501->externalMethod(11, &uLocked) == kIOReturnSuccess && std::memcmp(outPlain, plain40, 40) == 0);
        // Non-privileged session clients (useractivityd/sharingd/rapportd) get strictly read-only own-session state.
        gCallerUid = 501;
        IOUserClient *sessClient = nullptr;
        assert(service->newUserClient(&sessionApp, &sessionApp, 0, nullptr, &sessClient) == kIOReturnSuccess && sessClient);
        IOUserClient *userBtClient = nullptr;
        assert(service->newUserClient(&userBt, &userBt, 0, &userBtClient) == kIOReturnSuccess && userBtClient);
        for (IOUserClient *roClient : {sessClient, userBtClient}) {
            for (uint64_t okBag : {uint64_t(0), devBag, hSess, h501}) {
                uint64_t lsOut = 0;
                IOExternalMethodArguments lsArgs{&okBag, 1, &lsOut, 1};
                assert(roClient->externalMethod(7, &lsArgs) == kIOReturnSuccess && lsOut == 4);
                for (uint32_t sel : {17u, 35u}) {
                    IOExternalMethodArguments dsArgs{&okBag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
                    assert(roClient->externalMethod(sel, &dsArgs) == kIOReturnSuccess);
                    std::map<std::string, int64_t> decState;
                    assert(decodeDerState(stateBuf, dsArgs.structureOutputSize, decState));
                    assert(decState["sls"] == 0 && decState["ss"] == 4);
                }
                uint64_t genIn[2] = {okBag, 7}, genVal = 99;
                IOExternalMethodArguments genArgs{genIn, 2, &genVal, 1};
                assert(roClient->externalMethod(40, &genArgs) == kIOReturnSuccess && genVal == 0);
                IOExternalMethodArguments cfArgs{&okBag, 1};
                assert(roClient->externalMethod(160, &cfArgs) == kIOReturnSuccess);
            }
            // Cross-UID (-502) and caller's own dynamic handle (createdHandle) remain invisible without access-keychain-keys.
            for (uint64_t deniedBag : {h502, createdHandle}) {
                uint64_t lsOut = 0;
                IOExternalMethodArguments lsArgs{&deniedBag, 1, &lsOut, 1};
                assert(roClient->externalMethod(7, &lsArgs) == kAksError);
                for (uint32_t sel : {17u, 35u}) {
                    IOExternalMethodArguments dsArgs{&deniedBag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
                    assert(roClient->externalMethod(sel, &dsArgs) == kAksError);
                }
                uint64_t genIn[2] = {deniedBag, 7}, genVal = 99;
                IOExternalMethodArguments genArgs{genIn, 2, &genVal, 1};
                assert(roClient->externalMethod(40, &genArgs) == kAksError);
                IOExternalMethodArguments cfArgs{&deniedBag, 1};
                assert(roClient->externalMethod(160, &cfArgs) == kAksError);
            }
            // User-bag UUID stays restricted to access-keychain-keys clients.
            uint8_t tmpUuid[16]{};
            IOExternalMethodArguments idSess{&hSess, 1, nullptr, 0, tmpUuid, sizeof(tmpUuid)};
            assert(roClient->externalMethod(23, &idSess) == kAksError);
            // Every mutating or key operation remains strictly rejected with kIOReturnNotPermitted.
            for (uint64_t targetBag : {uint64_t(0), hSess}) {
                uint64_t wIn[2] = {targetBag, 7}, wOut = 0;
                uint8_t keyBuf[16]{1}, outBuf[32]{};
                IOExternalMethodArguments wArgs{wIn, 2, &wOut, 1, outBuf, sizeof(outBuf), nullptr, 0, keyBuf, sizeof(keyBuf)};
                assert(roClient->externalMethod(10, &wArgs) == kIOReturnNotPermitted);
                IOExternalMethodArguments uArgs{wIn, 2, nullptr, 0, keyBuf, sizeof(keyBuf), nullptr, 0, outBuf, 24};
                assert(roClient->externalMethod(11, &uArgs) == kIOReturnNotPermitted);
            }
            uint64_t dummyOut = 0;
            uint8_t dummyBuf[64]{};
            IOExternalMethodArguments crArgs{nullptr, 0, &dummyOut, 1};
            assert(roClient->externalMethod(2, &crArgs) == kIOReturnNotPermitted);
            IOExternalMethodArguments cpArgs{&hSess, 1, nullptr, 0, dummyBuf, sizeof(dummyBuf)};
            assert(roClient->externalMethod(3, &cpArgs) == kIOReturnNotPermitted);
            IOExternalMethodArguments ldArgs{nullptr, 0, &dummyOut, 1, nullptr, 0, nullptr, 0, ukbBlob, 36};
            assert(roClient->externalMethod(6, &ldArgs) == kIOReturnNotPermitted);
            for (uint64_t mutBag : {hSess, h501, createdHandle}) {
                IOExternalMethodArguments mArgs{&mutBag, 1};
                assert(roClient->externalMethod(4, &mArgs) == kIOReturnNotPermitted);
                assert(roClient->externalMethod(12, &mArgs) == kIOReturnNotPermitted);
                assert(roClient->externalMethod(13, &mArgs) == kIOReturnNotPermitted);
            }
        }
        // Session lock/unlock mutations by secd501 are reflected to read-only session clients in real time.
        IOExternalMethodArguments lockSess{&hSess, 1};
        assert(secd501->externalMethod(13, &lockSess) == kIOReturnSuccess);
        {
            uint64_t stSess = 0;
            IOExternalMethodArguments lsSess{&hSess, 1, &stSess, 1};
            assert(sessClient->externalMethod(7, &lsSess) == kIOReturnSuccess && stSess == 1);
            IOExternalMethodArguments dsSess{&h501, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(sessClient->externalMethod(35, &dsSess) == kIOReturnSuccess);
            std::map<std::string, int64_t> decLocked;
            assert(decodeDerState(stateBuf, dsSess.structureOutputSize, decLocked) && decLocked["sls"] == 1);
        }
        assert(secd501->externalMethod(12, &lockSess) == kIOReturnSuccess);
        {
            uint64_t stSess = 0;
            IOExternalMethodArguments lsSess{&hSess, 1, &stSess, 1};
            assert(sessClient->externalMethod(7, &lsSess) == kIOReturnSuccess && stSess == 4);
        }
        // Defensive guard: a non-admin client with UID 0 cannot use read-only session resolution.
        gCallerUid = 0;
        IOUserClient *uid0Ro = nullptr;
        assert(service->newUserClient(&sessionApp, &sessionApp, 0, nullptr, &uid0Ro) == kIOReturnSuccess && uid0Ro);
        for (uint64_t badBag : {hSess, h501}) {
            uint64_t stZero = 0;
            IOExternalMethodArguments lsZero{&badBag, 1, &stZero, 1};
            assert(uid0Ro->externalMethod(7, &lsZero) == kAksError);
        }
        uid0Ro->release();
        userBtClient->release();
        sessClient->release();

        assert(secd501->externalMethod(4, &lk) == kIOReturnSuccess);
        assert(secd501->externalMethod(7, &ls) == kAksError);
    }

    // 4. Cross-reboot persistence: fresh AppleKeyStore instance loads saved UKB1 blob, starts locked, unlocks & unwraps.
    {
        auto *rebooted = new AppleKeyStore;
        assert(rebooted->start(nullptr));
        gCallerUid = 501;
        IOUserClient *s501 = nullptr;
        assert(rebooted->newUserClient(&userSecd, &userSecd, 0, nullptr, &s501) == kIOReturnSuccess && s501);
        gCallerUid = 502;
        IOUserClient *s502 = nullptr;
        assert(rebooted->newUserClient(&userSecd, &userSecd, 0, nullptr, &s502) == kIOReturnSuccess && s502);

        // UID 502 and tampered blobs cannot load UID 501's user.kb.
        uint64_t loaded = 0;
        IOExternalMethodArguments ld502{nullptr, 0, &loaded, 1, nullptr, 0, nullptr, 0, ukbBlob, 36};
        assert(s502->externalMethod(6, &ld502) == kAksError);
        ukbBlob[10] ^= 1;
        IOExternalMethodArguments ldBad{nullptr, 0, &loaded, 1, nullptr, 0, nullptr, 0, ukbBlob, 36};
        assert(s501->externalMethod(6, &ldBad) == kAksError);
        ukbBlob[10] ^= 1;

        // Changing ECID invalidates UKB1 load.
        gChosenChipId.data[0] = 9;
        assert(s501->externalMethod(6, &ldBad) == kAksError);
        gChosenChipId.data[0] = 1;

        IOExternalMethodArguments ldOk{nullptr, 0, &loaded, 1, nullptr, 0, nullptr, 0, ukbBlob, 36};
        assert(s501->externalMethod(6, &ldOk) == kIOReturnSuccess && loaded >= 1);
        uint64_t st = 0;
        IOExternalMethodArguments ls{&loaded, 1, &st, 1};
        assert(s501->externalMethod(7, &ls) == kIOReturnSuccess && st == 1);
        uint64_t dw[2] = {loaded, 8};
        IOExternalMethodArguments uBoot{dw, 2, nullptr, 0, outPlain, sizeof(outPlain), nullptr, 0, dynCipher, 48};
        assert(s501->externalMethod(11, &uBoot) == kAksError);
        IOExternalMethodArguments ul{&loaded, 1};
        assert(s501->externalMethod(12, &ul) == kIOReturnSuccess);
        assert(s501->externalMethod(11, &uBoot) == kIOReturnSuccess && std::memcmp(outPlain, plain40, 40) == 0);

        // Implicit -2 also unwraps pre-reboot ciphertext without explicit load.
        IOExternalMethodArguments uImp{w501c6, 2, nullptr, 0, outPlain, sizeof(outPlain), nullptr, 0, userCipher6, 48};
        assert(s501->externalMethod(11, &uImp) == kIOReturnSuccess && std::memcmp(outPlain, plain40, 40) == 0);

        // Slot table capacity bound (16 slots): 17th create fails cleanly, release restores capacity.
        std::vector<uint64_t> handles = {loaded};
        for (size_t i = 1; i < 16; ++i) {
            uint64_t h = 0;
            IOExternalMethodArguments cr{nullptr, 0, &h, 1};
            assert(s501->externalMethod(2, &cr) == kIOReturnSuccess && h >= 1);
            handles.push_back(h);
        }
        uint64_t extra = 0;
        IOExternalMethodArguments crFull{nullptr, 0, &extra, 1};
        assert(s501->externalMethod(2, &crFull) == kAksError);
        IOExternalMethodArguments rel{&handles.back(), 1};
        assert(s501->externalMethod(4, &rel) == kIOReturnSuccess);
        handles.pop_back();
        assert(s501->externalMethod(2, &crFull) == kIOReturnSuccess);
        handles.push_back(extra);
        for (uint64_t h : handles) {
            IOExternalMethodArguments r{&h, 1};
            assert(s501->externalMethod(4, &r) == kIOReturnSuccess);
        }

        // 5. Concurrent multi-threaded create/wrap/unwrap/lock/unlock/release across 4 threads.
        std::vector<std::thread> workers;
        for (uint32_t t = 0; t < 4; ++t) {
            workers.emplace_back([&, t]() {
                gCallerUid = 600 + t;
                IOUserClient *c = nullptr;
                assert(rebooted->newUserClient(&userSecd, &userSecd, 0, nullptr, &c) == kIOReturnSuccess && c);
                for (int iter = 0; iter < 25; ++iter) {
                    uint64_t h = 0, clsOut = 0;
                    uint8_t pt[24]{}, ct[32]{}, rt[32]{};
                    pt[0] = static_cast<uint8_t>(t); pt[1] = static_cast<uint8_t>(iter);
                    IOExternalMethodArguments cr{nullptr, 0, &h, 1};
                    assert(c->externalMethod(2, &cr) == kIOReturnSuccess);
                    uint64_t in[2] = {h, static_cast<uint64_t>(6 + (iter & 3))};
                    IOExternalMethodArguments w{in, 2, &clsOut, 1, ct, sizeof(ct), nullptr, 0, pt, sizeof(pt)};
                    assert(c->externalMethod(10, &w) == kIOReturnSuccess);
                    IOExternalMethodArguments lk{&h, 1};
                    assert(c->externalMethod(13, &lk) == kIOReturnSuccess);
                    assert(c->externalMethod(12, &lk) == kIOReturnSuccess);
                    IOExternalMethodArguments u{in, 2, nullptr, 0, rt, sizeof(rt), nullptr, 0, ct, w.structureOutputSize};
                    assert(c->externalMethod(11, &u) == kIOReturnSuccess && std::memcmp(rt, pt, sizeof(pt)) == 0);
                    assert(c->externalMethod(4, &lk) == kIOReturnSuccess);
                }
                c->release();
            });
        }
        for (auto &w : workers)
            w.join();

        s502->release();
        s501->release();
        rebooted->stop(nullptr);
        rebooted->release();
    }

    secd502->release();
    secd501->release();
    secd->release();
    service->stop(nullptr);
    service->release();
    return 0;
}
