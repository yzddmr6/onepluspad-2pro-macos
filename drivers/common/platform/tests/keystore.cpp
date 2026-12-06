// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <initializer_list>
#include <map>
#include <thread>
#include <vector>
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
        uint64_t v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(p[i])));
        for (size_t k = 1; k < il; ++k)
            v = (v << 8) | p[i + k];
        i = end;
        out[key] = static_cast<int64_t>(v);
    }
    return true;
}

IOUserClient *openAs(AppleKeyStore *service, MockTask &task, uid_t uid)
{
    gCurrentUid = uid;
    IOUserClient *client = nullptr;
    IOReturn rc = service->newUserClient(&task, &task, 0, nullptr, &client);
    assert(rc == kIOReturnSuccess && client);
    return client;
}

void destroyService(AppleKeyStore *service)
{
    service->stop(nullptr);
    service->free();
    service->release();
}
}  // namespace

int main()
{
    auto *service = new AppleKeyStore;
    assert(service->start(nullptr) && service->publications == 1);

    // Real macOS 27.3 caller profiles (verified from 26C5035r OS volume).
    MockTask loginwindow{true, {"com.apple.keystore.console", "com.apple.keystore.domain.console",
                                "com.apple.keystore.config.set", "com.apple.keystore.stash.access"}};
    MockTask keybagd{true, {"com.apple.keystore.config.bind_kek_to_kb", "com.apple.keystore.config.set.user_uuid",
                            "com.apple.keystore.stash.access", "com.apple.keystore.filevault"}};
    MockTask opendirectoryd{true, {"com.apple.keystore.domain.select", "com.apple.keystore.filevault"}};
    MockTask apfs{true, {"com.apple.keystore.filevault"}};
    MockTask laRemote{false, {"com.apple.keystore.console", "com.apple.keystore.device",
                              "com.apple.keystore.device.verify", "com.apple.keystore.filevault"}};
    MockTask authd{true, {"com.apple.keystore.console", "com.apple.keystore.filevault"}};
    MockTask securityAgent{false, {"com.apple.keystore.console"}};
    MockTask plainNonRoot{false, {}};
    MockTask userBt{false, {"com.apple.BluetoothServices"}};
    MockTask nonRootAksd{false, {"com.apple.keystore.domain.select", "com.apple.keystore.config.set.user_uuid"}};

    MockTask bluetoothd{true, {"com.apple.BluetoothServices"}};
    MockTask systemSecd{true, {"com.apple.keystore.access-keychain-keys"}};
    MockTask coreauthd{true, {"com.apple.keystore.access-keychain-keys", "com.apple.keystore.device",
                              "com.apple.keystore.device.verify", "com.apple.keystore.filevault"}};
    MockTask userSecd{false, {"com.apple.keystore.access-keychain-keys"}};
    MockTask applekeystored{true, {"com.apple.keystore.domain.select", "com.apple.keystore.config.set.user_uuid",
                                   "com.apple.keystore.config.bind_kek_to_kb", "com.apple.keystore.device",
                                   "com.apple.keystore.filevault", "com.apple.keystore.stash.access"}};

    // Closed whitelist boundary: every unlisted caller (including non-root without entitlement and LA UI/daemons)
    // receives kIOReturnNotReady on open().
    for (MockTask *caller : {&loginwindow, &keybagd, &opendirectoryd, &apfs, &laRemote, &authd,
                             &securityAgent, &plainNonRoot, &userBt, &nonRootAksd}) {
        IOUserClient *out = reinterpret_cast<IOUserClient *>(1);
        assert(service->newUserClient(caller, caller, 0, nullptr, &out) == kIOReturnNotReady && !out);
        out = reinterpret_cast<IOUserClient *>(1);
        assert(service->newUserClient(caller, caller, 0, &out) == kIOReturnNotReady && !out);
    }
    assert(service->newUserClient(nullptr, &systemSecd, 0, nullptr, nullptr) == kIOReturnNotReady);

    // 1. bluetoothd (root + BluetoothServices -> kCapState): system state only; -501 state returns NotFound;
    //    key wrap/unwrap and keybag management return NotPermitted.
    IOUserClient *btClient = openAs(service, bluetoothd, 0);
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
        uint64_t uid501Bag = static_cast<uint64_t>(static_cast<int64_t>(-501));
        uint8_t stateBuf[256]{};
        for (uint32_t sel : {17u, 35u}) {
            IOExternalMethodArguments s{&uid501Bag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(btClient->externalMethod(sel, &s) == kIOReturnNotFound);
        }
        uint64_t wrapIn[2] = {0, 7}, wrapOut = 0;
        uint8_t key[16]{1}, blob[32]{};
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, key, sizeof(key)};
        assert(btClient->externalMethod(10, &w) == kIOReturnNotPermitted);
        IOExternalMethodArguments u{wrapIn, 2, nullptr, 0, key, sizeof(key), nullptr, 0, blob, 24};
        assert(btClient->externalMethod(11, &u) == kIOReturnNotPermitted);
        for (uint32_t bagSel : {2u, 3u, 4u, 5u, 6u, 12u, 13u}) {
            IOExternalMethodArguments b{wrapIn, 1, &wrapOut, 1};
            assert(btClient->externalMethod(bagSel, &b) == kIOReturnNotPermitted);
        }
    }
    assert(btClient->clientClose() == kIOReturnSuccess && btClient->terminated);
    btClient->release();

    // 2. coreauthd (root UID 0 + access-keychain-keys -> kCapState | kCapKeys):
    //    querying -501 device state returns kIOReturnNotFound (keeping LocalAuthentication on OpenDirectory/acm_fastsim).
    {
        IOUserClient *ca = openAs(service, coreauthd, 0);
        uint64_t uid501Bag = static_cast<uint64_t>(static_cast<int64_t>(-501));
        uint8_t stateBuf[256]{};
        for (uint32_t sel : {17u, 35u}) {
            IOExternalMethodArguments s{&uid501Bag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(ca->externalMethod(sel, &s) == kIOReturnNotFound);
        }
        uint64_t uid501 = 501, sysOut = 0;
        IOExternalMethodArguments gs{&uid501, 1, &sysOut, 1};
        assert(ca->externalMethod(14, &gs) == kIOReturnNotFound);
        ca->release();
    }

    // 3. System secd (root UID 0 + access-keychain-keys): system keybag works and remains bit-for-bit compatible
    //    with upstream 58e5461 / existing Bluetooth link-key blobs.
    IOUserClient *secd = openAs(service, systemSecd, 0);
    assert(secd->externalMethod(7, nullptr) == kAksError);

    for (uint32_t sel : {0u, 9u, 26u, 27u, 55u, 101u, 102u, 160u}) {
        IOExternalMethodArguments h{};
        assert(secd->externalMethod(sel, &h) == kIOReturnSuccess);
    }
    for (uint32_t bagSel : {2u, 3u, 4u, 5u, 6u, 12u, 13u}) {
        uint64_t hIn[2] = {1, 501}, hOut = 0;
        IOExternalMethodArguments b{hIn, 1, &hOut, 1};
        assert(secd->externalMethod(bagSel, &b) == kIOReturnNotPermitted);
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

    // Upstream 58e5461 system-bag compatibility + identity binding + tamper rejection.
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

    // Round-trip boundary lengths (1, 33, 256) and reject user bags & unsupported selectors for root secd.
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
    for (uint32_t sel : {1u, 8u, 15u, 16u, 18u, 31u, 36u, 43u, 73u, 74u, 78u, 142u, 1000u}) {
        IOExternalMethodArguments x{wrapIn, 2, &wrapOut, 1, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &x) == kAksError);
    }

    // 4. Per-user session secd (UID 501 & UID 502): deterministic single bag per UID, class & UID isolation.
    IOUserClient *secd501 = openAs(service, userSecd, 501);
    IOUserClient *secd502 = openAs(service, userSecd, 502);
    const uint64_t hSession = static_cast<uint64_t>(static_cast<int64_t>(-2));
    const uint64_t h501 = static_cast<uint64_t>(static_cast<int64_t>(-501));
    const uint64_t h502 = static_cast<uint64_t>(static_cast<int64_t>(-502));
    uint8_t uuid501a[16]{}, uuid501b[16]{}, uuid502[16]{}, wrapped501[64]{}, wrapped501c6[64]{};
    {
        IOExternalMethodArguments a{&hSession, 1, nullptr, 0, uuid501a, sizeof(uuid501a)};
        IOExternalMethodArguments b{&h501, 1, nullptr, 0, uuid501b, sizeof(uuid501b)};
        IOExternalMethodArguments c{&h502, 1, nullptr, 0, uuid502, sizeof(uuid502)};
        assert(secd501->externalMethod(23, &a) == kIOReturnSuccess);
        assert(secd501->externalMethod(23, &b) == kIOReturnSuccess);
        assert(secd502->externalMethod(23, &c) == kIOReturnSuccess);
        assert(std::memcmp(uuid501a, uuid501b, 16) == 0);
        assert(std::memcmp(uuid501a, uuid502, 16) != 0);
        assert(hex(uuid501a, 16) != kExpectedUuid);

        // Wrap via -2 (class 7 and class 6), unwrap via -501; reject cross-class and cross-UID unwrap.
        uint64_t wIn7[2] = {hSession, 7}, wIn6[2] = {hSession, 6}, uIn501[2] = {h501, 7}, uIn502[2] = {h502, 7};
        IOExternalMethodArguments w7{wIn7, 2, &wrapOut, 1, wrapped501, sizeof(wrapped501), nullptr, 0, plain40, 40};
        IOExternalMethodArguments w6{wIn6, 2, &wrapOut, 1, wrapped501c6, sizeof(wrapped501c6), nullptr, 0, plain40, 40};
        assert(secd501->externalMethod(10, &w7) == kIOReturnSuccess && w7.structureOutputSize == 48 && wrapOut == 7);
        assert(secd501->externalMethod(10, &w6) == kIOReturnSuccess && w6.structureOutputSize == 48 && wrapOut == 6);
        assert(std::memcmp(wrapped501, wrapped501c6, 48) != 0);
        assert(std::memcmp(wrapped501, blob, 48) != 0);

        IOExternalMethodArguments u501{uIn501, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501->externalMethod(11, &u501) == kIOReturnSuccess && u501.structureOutputSize == 40);
        assert(std::memcmp(back, plain40, 40) == 0);

        IOExternalMethodArguments wrongClass{wIn6, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501->externalMethod(11, &wrongClass) == kAksError);
        IOExternalMethodArguments crossUid{uIn502, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd502->externalMethod(11, &crossUid) == kAksError);
        // UID 501 cannot access UID 502's handle; device state returns kIOReturnNotFound.
        IOExternalMethodArguments badOther{&h502, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd501->externalMethod(17, &badOther) == kIOReturnNotFound);
        assert(secd501->externalMethod(35, &badOther) == kIOReturnNotFound);

        // UID 501 device state reports signed negative bh = -501 and sls = 0.
        IOExternalMethodArguments ownState{&h501, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd501->externalMethod(35, &ownState) == kIOReturnSuccess);
        std::map<std::string, int64_t> decoded;
        assert(decodeDerState(stateBuf, ownState.structureOutputSize, decoded));
        assert(decoded["sls"] == 0 && decoded["bh"] == -501);

        // aks_get_system(-3) and aks_get_system(501) return sign-extended -501 for UID 501 secd.
        uint64_t outH = 0, reqSelf = 501, reqOther = 502;
        IOExternalMethodArguments gs1{&devBag, 1, &outH, 1};
        assert(secd501->externalMethod(14, &gs1) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);
        IOExternalMethodArguments gs2{&reqSelf, 1, &outH, 1};
        assert(secd501->externalMethod(14, &gs2) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);
        IOExternalMethodArguments gs3{&reqOther, 1, &outH, 1};
        assert(secd501->externalMethod(14, &gs3) == kIOReturnNotFound);
    }

    // 5. applekeystored (root UID 0 + domain.select + config.set.user_uuid -> kCapState | kCapBags):
    //    first-boot create/save/set_system/unload lifecycle, lock/unlock gating, and no wrap/unwrap privilege.
    IOUserClient *aksd = openAs(service, applekeystored, 0);
    uint8_t userKbBlob[32]{};
    size_t userKbLen = 0;
    {
        // applekeystored cannot wrap or unwrap keys.
        uint64_t wIn[2] = {h501, 7};
        IOExternalMethodArguments w{wIn, 2, &wrapOut, 1, wrapped, sizeof(wrapped), nullptr, 0, plain40, 40};
        assert(aksd->externalMethod(10, &w) == kIOReturnNotPermitted);
        IOExternalMethodArguments u{wIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(aksd->externalMethod(11, &u) == kIOReturnNotPermitted);

        // Before registration, aks_get_system(501) and device_state(-501) return NotFound.
        uint64_t req501 = 501, outH = 0;
        IOExternalMethodArguments gs{&req501, 1, &outH, 1};
        assert(aksd->externalMethod(14, &gs) == kIOReturnNotFound);
        IOExternalMethodArguments ds0{&h501, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(aksd->externalMethod(35, &ds0) == kIOReturnNotFound);

        // Create -> save (before set_system, unbound) -> set_system(1, 501) -> unload(1).
        uint64_t createIn[6] = {1, 0, 0, 0, 0, 0}, stagedH = 0;
        IOExternalMethodArguments cr{createIn, 6, &stagedH, 1};
        assert(aksd->externalMethod(2, &cr) == kIOReturnSuccess && stagedH == 1);

        IOExternalMethodArguments sv{&stagedH, 1, nullptr, 0, userKbBlob, sizeof(userKbBlob)};
        assert(aksd->externalMethod(3, &sv) == kIOReturnSuccess && sv.structureOutputSize == kUserBlobBytes);
        userKbLen = sv.structureOutputSize;

        uint64_t setIn[4] = {stagedH, 501, 0, 0};
        IOExternalMethodArguments ss{setIn, 4};
        assert(aksd->externalMethod(5, &ss) == kIOReturnSuccess);

        IOExternalMethodArguments gsAfter{&req501, 1, &outH, 1};
        assert(aksd->externalMethod(14, &gsAfter) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);

        // Unloading staging handle 1 clears staging without unregistering -501.
        IOExternalMethodArguments unl{&stagedH, 1};
        assert(aksd->externalMethod(4, &unl) == kIOReturnSuccess);
        assert(aksd->externalMethod(4, &unl) == kAksError);
        assert(aksd->externalMethod(14, &gsAfter) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);

        // Locking -501 gates secd501 wrap/unwrap; unlocking restores it.
        IOExternalMethodArguments lk{&h501, 1};
        assert(aksd->externalMethod(13, &lk) == kIOReturnSuccess);
        uint64_t lockSt = 0;
        IOExternalMethodArguments ls{&h501, 1, &lockSt, 1};
        assert(aksd->externalMethod(7, &ls) == kIOReturnSuccess && lockSt == kLockedState);
        uint64_t uIn501[2] = {h501, 7};
        IOExternalMethodArguments blocked{uIn501, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501->externalMethod(11, &blocked) == kAksError);

        uint64_t unlkIn[3] = {h501, 0, 0};
        IOExternalMethodArguments ulk{unlkIn, 3};
        assert(aksd->externalMethod(12, &ulk) == kIOReturnSuccess);
        assert(aksd->externalMethod(7, &ls) == kIOReturnSuccess && lockSt == kUnlockedSinceBoot);
        assert(secd501->externalMethod(11, &blocked) == kIOReturnSuccess && std::memcmp(back, plain40, 40) == 0);

        // No kMaxUserBags=16 cap: register 25 distinct UIDs (501..525) cleanly.
        for (uint32_t uid = 502; uid <= 525; ++uid) {
            uint64_t h = 0;
            IOExternalMethodArguments c{createIn, 6, &h, 1};
            assert(aksd->externalMethod(2, &c) == kIOReturnSuccess && h == 1);
            uint64_t si[4] = {h, uid, 0, 0};
            IOExternalMethodArguments s{si, 4};
            assert(aksd->externalMethod(5, &s) == kIOReturnSuccess);
            IOExternalMethodArguments u1{&h, 1};
            assert(aksd->externalMethod(4, &u1) == kIOReturnSuccess);
            uint64_t req = uid, got = 0;
            IOExternalMethodArguments g{&req, 1, &got, 1};
            assert(aksd->externalMethod(14, &g) == kIOReturnSuccess && static_cast<int64_t>(got) == -static_cast<int64_t>(uid));
        }

        // Concurrent queries across threads under IOLock (verified by ASan/UBSan).
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&]() {
                for (int iter = 0; iter < 50; ++iter) {
                    uint64_t uIn[2] = {h501, 7};
                    uint8_t outBuf[64]{};
                    IOExternalMethodArguments uReq{uIn, 2, nullptr, 0, outBuf, sizeof(outBuf), nullptr, 0, wrapped501, 48};
                    assert(secd501->externalMethod(11, &uReq) == kIOReturnSuccess);
                    assert(std::memcmp(outBuf, plain40, 40) == 0);
                }
            });
        }
        for (auto &th : workers)
            th.join();
    }

    secd->release();
    secd501->release();
    secd502->release();
    aksd->release();
    destroyService(service);

    // 6. Simulated reboot: fresh AppleKeyStore instance; applekeystored loads saved user.kb blob (via descriptor),
    //    calls set_system + unlock, and secd501 unwraps the pre-reboot blob bit-for-bit.
    auto *rebooted = new AppleKeyStore;
    assert(rebooted->start(nullptr));
    IOUserClient *aksd2 = openAs(rebooted, applekeystored, 0);
    IOUserClient *secd501r = openAs(rebooted, userSecd, 501);
    {
        // Reject tampered user.kb blob and wrong-device user.kb blob.
        userKbBlob[userKbLen - 1] ^= 1;
        uint64_t badH = 0;
        IOExternalMethodArguments badLoad{nullptr, 0, &badH, 1, nullptr, 0, nullptr, 0, userKbBlob, static_cast<uint32_t>(userKbLen)};
        assert(aksd2->externalMethod(6, &badLoad) == kAksError);
        userKbBlob[userKbLen - 1] ^= 1;

        gChosenChipId.data[0] ^= 1;
        assert(aksd2->externalMethod(6, &badLoad) == kAksError);
        gChosenChipId.data[0] ^= 1;

        // Load valid user.kb via structureInputDescriptor -> set_system(1, 501) -> starts locked -> unlock(-501).
        IOMemoryDescriptor inDesc;
        std::memcpy(inDesc.bytes, userKbBlob, userKbLen);
        inDesc.length = userKbLen;
        uint64_t loadedH = 0;
        IOExternalMethodArguments loadArgs{nullptr, 0, &loadedH, 1, nullptr, 0, nullptr, 0, nullptr, 0, &inDesc, static_cast<uint32_t>(userKbLen)};
        assert(aksd2->externalMethod(6, &loadArgs) == kIOReturnSuccess && loadedH == 1);
        assert(inDesc.prepared == 1 && inDesc.completed == 1);

        uint64_t setIn[4] = {loadedH, 501, 0, 0};
        IOExternalMethodArguments ss{setIn, 4};
        assert(aksd2->externalMethod(5, &ss) == kIOReturnSuccess);

        // Save bound blob for 501 and verify it cannot be bound to 502.
        uint8_t boundBlob[32]{};
        IOExternalMethodArguments sv501{&h501, 1, nullptr, 0, boundBlob, sizeof(boundBlob)};
        assert(aksd2->externalMethod(3, &sv501) == kIOReturnSuccess && sv501.structureOutputSize == kUserBlobBytes);

        // After load + set_system, bag starts locked until unlock_bag is called.
        IOExternalMethodArguments dsLocked{&h501, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(aksd2->externalMethod(35, &dsLocked) == kIOReturnSuccess);
        std::map<std::string, int64_t> decoded;
        assert(decodeDerState(stateBuf, dsLocked.structureOutputSize, decoded));
        assert(decoded["sls"] == 1 && decoded["bh"] == -501);

        uint64_t unlkIn[3] = {h501, 0, 0};
        IOExternalMethodArguments ulk{unlkIn, 3};
        assert(aksd2->externalMethod(12, &ulk) == kIOReturnSuccess);
        IOExternalMethodArguments unl{&loadedH, 1};
        assert(aksd2->externalMethod(4, &unl) == kIOReturnSuccess);

        // Pre-reboot secd501 blob unwraps cleanly after reboot!
        uint64_t uIn501[2] = {h501, 7};
        IOExternalMethodArguments u501{uIn501, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501r->externalMethod(11, &u501) == kIOReturnSuccess && u501.structureOutputSize == 40);
        assert(std::memcmp(back, plain40, 40) == 0);

        // A UID-501-bound blob cannot be bound to UID 502 via set_system.
        uint64_t h2 = 0;
        IOExternalMethodArguments l2{nullptr, 0, &h2, 1, nullptr, 0, nullptr, 0, boundBlob, kUserBlobBytes};
        assert(aksd2->externalMethod(6, &l2) == kIOReturnSuccess && h2 == 1);
        uint64_t crossSet[4] = {h2, 502, 0, 0};
        IOExternalMethodArguments cs{crossSet, 4};
        assert(aksd2->externalMethod(5, &cs) == kAksError);
    }

    secd501r->release();
    aksd2->release();
    destroyService(rebooted);
    return 0;
}
