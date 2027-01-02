// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); std::abort(); } } while (0)

namespace {
using IOReturn = int;
constexpr IOReturn kIOReturnSuccess = 0;
struct OSObject {};
int keyFailure = -1, numberFailure = -1, keyCalls, numberCalls, liveKeys, liveNumbers;
struct OSSymbol {
    std::string name;
    static const OSSymbol *withCString(const char *name)
    {
        if (keyCalls++ == keyFailure) return nullptr;
        ++liveKeys;
        return new OSSymbol{name};
    }
    void release() const { --liveKeys; delete this; }
};
struct OSNumber {
    uint32_t value;
    static OSNumber *withNumber(uint32_t value, unsigned bits)
    {
        CHECK(bits == 32);
        if (numberCalls++ == numberFailure) return nullptr;
        ++liveNumbers;
        return new OSNumber{value};
    }
    void release() { --liveNumbers; delete this; }
};
using Table = std::map<std::string, uint32_t>;
// Model the XNU property lock: a reader at each mutation either copies immediately or waits until the
// outer runPropertyAction ends. This enumerates interleavings, without blocking a writer on its reader.
struct IORegistryEntry : OSObject {
    using Action = IOReturn (*)(OSObject *, void *, void *, void *, void *);
    Table table;
    std::vector<Table> observed;
    std::string failSet;
    bool locked = false;
    unsigned blocked = 0, actions = 0;
    void reader()
    {
        if (locked) ++blocked;
        else observed.push_back(table);
    }
    bool setProperty(const OSSymbol *key, OSNumber *value)
    {
        const bool ok = key->name != failSet;
        if (ok) table[key->name] = value->value;
        reader();
        return ok;
    }
    void removeProperty(const OSSymbol *key) { table.erase(key->name); reader(); }
    IOReturn runPropertyAction(Action action, OSObject *target, void *arg)
    {
        CHECK(!locked);
        ++actions;
        locked = true;
        const auto result = action(target, arg, nullptr, nullptr, nullptr);
        locked = false;
        reader();
        return result;
    }
};
#include "FrequencyReport.inc"

void report(IORegistryEntry &registry, unsigned domain, uint32_t target, uint32_t current, int32_t status, bool currentValid = true)
{
    keyCalls = numberCalls = 0;
    registry.observed.clear();
    registry.blocked = registry.actions = 0;
    publishFrequencyReport(&registry, domain, target, current, currentValid && !status, status);
    CHECK(!liveKeys && !liveNumbers);
}

void testPublication()
{
    IORegistryEntry registry;
    report(registry, 0, 384000, 384000, 0);
    report(registry, 1, 1689600, 1689600, 0);
    const auto old = registry.table;
    report(registry, 1, 4320000, 4320000, 0);
    for (const auto &snapshot : registry.observed)
        CHECK(snapshot.at("cpu1-target-khz") == snapshot.at("cpu1-current-khz"));
    CHECK(registry.actions == 1 && registry.blocked == 3 && registry.observed.size() == 1);
    CHECK(registry.observed.front() == registry.table);
    CHECK(registry.table.at("cpu1-target-khz") == 4320000 && registry.table.at("cpu1-current-khz") == 4320000);
    CHECK(registry.table.at("cpu0-current-khz") == old.at("cpu0-current-khz"));
    // A genuine lower feedback value remains visible, not rewritten to the target.
    report(registry, 1, 4320000, 3283200, 0);
    CHECK(registry.table.at("cpu1-current-khz") == 3283200 && registry.table.at("cpu1-scmi-status") == 0);
    report(registry, 1, 4320000, 3283200, -2);
    CHECK(!registry.table.count("cpu1-current-khz") && registry.table.at("cpu1-scmi-status") == uint32_t(-2));
    report(registry, 1, 4320000, 0, 0);
    CHECK(registry.table.at("cpu1-current-khz") == 0 && registry.table.at("cpu1-scmi-status") == 0);
    report(registry, 1, 4320000, 0, 0, false);
    CHECK(!registry.table.count("cpu1-current-khz") && registry.table.at("cpu1-scmi-status") == 0);
}

void testFailures()
{
    const char *names[] = {"cpu1-target-khz", "cpu1-current-khz", "cpu1-scmi-status"};
    for (unsigned fault = 0; fault < 3; ++fault) {
        IORegistryEntry registry;
        report(registry, 1, 1689600, 1689600, 0);
        const auto old = registry.table;
        keyFailure = int(fault);
        report(registry, 1, 4320000, 4320000, 0);
        keyFailure = -1;
        CHECK(registry.table == old && registry.actions == 0 && registry.observed.empty());
        for (bool allocation : {true, false}) {
            report(registry, 1, 1689600, 1689600, 0);
            if (allocation) numberFailure = int(fault);
            else registry.failSet = names[fault];
            report(registry, 1, 4320000, 3283200, 0);
            numberFailure = -1;
            registry.failSet.clear();
            CHECK(registry.actions == 1 && registry.observed.size() == 1);
            CHECK(!registry.table.count(names[fault]));
            if (fault != 0) CHECK(registry.table.at(names[0]) == 4320000);
            if (fault != 1) CHECK(registry.table.at(names[1]) == 3283200);
            if (fault != 2) CHECK(registry.table.at(names[2]) == 0);
        }
    }
}
}

int main()
{
    testPublication();
    testFailures();
}
