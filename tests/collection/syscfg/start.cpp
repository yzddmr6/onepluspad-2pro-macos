// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../../../drivers/common/platform/DiagnosticDataReadOnly.cpp"

static void check(OSObject *source, bool canStart, bool canPublish, bool expected)
{
    IOService chosen;
    chosen.source = source;
    {
        AppleDiagnosticDataAccessReadOnly service;
        service.canStart = canStart;
        service.canPublish = canPublish;
        assert(service.start(&chosen) == expected);
        assert(service.registered == expected);
        assert(service.published == (expected ? source : nullptr));
    }
    assert(!source || source->references == 1);
}

int main()
{
    OSData erased;
    erased.bytes.fill(0xff);
    OSData emptyTable;
    emptyTable.bytes = {'g', 'f', 'C', 'S', 24, 0, 0, 0, 24};
    OSObject wrongType;

    check(&erased, true, true, true);
    check(&emptyTable, true, true, true);
    check(nullptr, true, true, false);
    check(&wrongType, true, true, false);
    check(&erased, false, true, false);
    check(&erased, true, false, false);
}
