// SPDX-License-Identifier: BSD-2-Clause-Patent
void publishFrequencyReport(IORegistryEntry *entry, unsigned domain, uint32_t targetKhz,
                            uint32_t currentKhz, bool currentValid, int32_t status)
{
    // IORegistryEntry::serializeProperties copies the table under the property lock. Publish all three
    // fields under that same recursive lock, after dropping the scheduler's fast-channel lock.
    struct Field {
        const OSSymbol *key;
        OSNumber *value;
    } fields[3]{};
    const char *suffixes[] = {"target-khz", "current-khz", "scmi-status"};
    const uint32_t values[] = {targetKhz, currentKhz, uint32_t(status)};
    bool haveKeys = true;
    for (unsigned i = 0; i < 3; ++i) {
        char name[48];
        snprintf(name, sizeof(name), "cpu%u-%s", domain, suffixes[i]);
        fields[i].key = OSSymbol::withCString(name);
        if (!fields[i].key) haveKeys = false;
        if (i != 1 || currentValid) fields[i].value = OSNumber::withNumber(values[i], 32);
    }
    if (haveKeys) {
        entry->runPropertyAction([](OSObject *target, void *arg, void *, void *, void *) -> IOReturn {
            auto *registry = static_cast<IORegistryEntry *>(target);
            auto *sample = static_cast<Field (*)[3]>(arg);
            for (const auto &field : *sample) {
                if (!field.value || !registry->setProperty(field.key, field.value))
                    registry->removeProperty(field.key);
            }
            return kIOReturnSuccess;
        }, entry, &fields);
    }
    for (const auto &field : fields) {
        if (field.value) field.value->release();
        if (field.key) field.key->release();
    }
}
