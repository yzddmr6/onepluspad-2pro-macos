// SPDX-License-Identifier: BSD-2-Clause-Patent
// Virtio.h against a hostile driver, and GuestTree.h's blob for dtc (argument: where to write it).
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "GuestTree.h"
#include "Virtio.h"

enum { GUEST = 0x90000000, BYTES = 0x4000, DESC = GUEST, AVAIL = GUEST + 0x1000, USED = GUEST + 0x2000, DATA = GUEST + 0x3000 };
static uint8_t *memory;
static struct region shared;
static unsigned interrupts, notified;
static void interrupt(struct device *d) { (void)d; ++interrupts; }
static void notify(struct device *d, unsigned queue) { (void)d; notified = queue + 1; }
static struct device d;
static unsigned resets;
static void reset(struct device *device) { (void)device; ++resets; }

static void store(uint64_t at, uint64_t v, unsigned n) { memcpy(memory + (at - GUEST), &v, n); }
static void describe(unsigned i, uint64_t at, uint32_t bytes, unsigned flags, unsigned next)
{
    store(DESC + 16 * i, at, 8);
    store(DESC + 16 * i + 8, bytes, 4);
    store(DESC + 16 * i + 12, flags, 2);
    store(DESC + 16 * i + 14, next, 2);
}
static void offer(unsigned slot, unsigned head)
{
    store(AVAIL + 4 + 2 * (slot % 8), head, 2);
    store(AVAIL + 2, slot + 1, 2);
}
static void start(uint64_t used)
{
    memset(memory, 0, BYTES);
    d = (struct device){.type = VIRTIO_BLOCK, .queues = 1, .features = 4, .shared = &shared, .notify = notify, .interrupt = interrupt};
    interrupts = notified = 0;
    virtio_write(&d, 0x24, 1);
    virtio_write(&d, 0x20, 3);
    virtio_write(&d, 0x70, 3 | VIRTIO_FEATURES_OK);
    assert(virtio_read(&d, 0x70, 4) & VIRTIO_FEATURES_OK);
    virtio_write(&d, 0x38, 8);
    virtio_write(&d, 0x80, (uint32_t)DESC);
    virtio_write(&d, 0x90, (uint32_t)AVAIL);
    virtio_write(&d, 0xa0, (uint32_t)used);
    virtio_write(&d, 0xa4, (uint32_t)(used >> 32));
    virtio_write(&d, 0x44, 1);
    virtio_write(&d, 0x70, 7 | VIRTIO_FEATURES_OK);
}
static void broken(void)
{
    struct buffer b[VQ_ENTRIES];
    uint16_t head;
    assert(!virtio_take(&d, 0, b, &head) && (d.status & VIRTIO_NEEDS_RESET) && interrupts == 1);
    virtio_write(&d, 0x70, 0);
    assert(!d.status && !d.queue[0].ready);
}

int main(int argc, char **argv)
{
    struct buffer b[VQ_ENTRIES];
    uint16_t head;
    memory = malloc(BYTES);
    shared = (struct region){memory, GUEST, BYTES};

    // Features: refused without the two required ones, and with one that was not offered.
    start(USED);
    virtio_write(&d, 0x70, 0);
    virtio_write(&d, 0x70, 3 | VIRTIO_FEATURES_OK);
    assert(!(d.status & VIRTIO_FEATURES_OK));
    virtio_write(&d, 0x24, 1);
    virtio_write(&d, 0x20, 3);
    virtio_write(&d, 0x24, 0);
    virtio_write(&d, 0x20, 8);
    virtio_write(&d, 0x70, 3 | VIRTIO_FEATURES_OK);
    assert(!(d.status & VIRTIO_FEATURES_OK));

    // A device can need more than the two; it hears of the reset.
    start(USED);
    d.needed = 4;
    d.reset = reset;
    virtio_write(&d, 0x70, 0);
    assert(resets == 1);
    virtio_write(&d, 0x24, 1);
    virtio_write(&d, 0x20, 3);
    virtio_write(&d, 0x70, 3 | VIRTIO_FEATURES_OK);
    assert(!(d.status & VIRTIO_FEATURES_OK));
    virtio_write(&d, 0x24, 0);
    virtio_write(&d, 0x20, 4);
    virtio_write(&d, 0x70, 3 | VIRTIO_FEATURES_OK);
    assert(d.status & VIRTIO_FEATURES_OK);

    // A device keeps buffers: until the reset, their queue stays where it is.
    start(USED);
    virtio_write(&d, 0x44, 0);
    virtio_write(&d, 0xa0, 0);
    assert(d.queue[0].ready && d.queue[0].used == USED);

    // Chains that belong together appear at once.
    start(USED);
    virtio_put(&d, 0, 2, 7);
    virtio_put(&d, 0, 3, 8);
    assert(!load(memory + 0x2002, 2) && load(memory + 0x2004 + 8, 4) == 3 && load(memory + 0x2004 + 12, 4) == 8);
    virtio_publish(&d, 0);
    assert(load(memory + 0x2002, 2) == 2);

    // A chain of two, across the wrap of the 16-bit indices.
    start(USED);
    d.queue[0].taken = d.queue[0].done = 0xffff;
    describe(3, DATA, 16, 1, 5);
    describe(5, DATA + 16, 100, 2, 0);
    offer(0xffff, 3);
    store(AVAIL + 2, 0, 2);
    assert(virtio_take(&d, 0, b, &head) == 2 && head == 3);
    assert(b[0].at == memory + 0x3000 && b[0].bytes == 16 && !b[0].write && b[1].bytes == 100 && b[1].write);
    assert(virtio_fill(b + 1, 1, (const uint8_t *)"hello", 5) == 5 && !memcmp(b[1].at, "hello", 5));
    assert(!virtio_fill(b, 1, (const uint8_t *)"hello", 5));
    virtio_give(&d, 0, head, 5);
    assert(load(memory + 0x2002, 2) == 0 && load(memory + 0x2004 + 8 * 7, 4) == 3 && load(memory + 0x2004 + 8 * 7 + 4, 4) == 5);
    assert(!virtio_take(&d, 0, b, &head) && !interrupts);

    // One interrupt until the guest acknowledges.
    virtio_raise(&d, VIRTIO_INT_USED);
    virtio_raise(&d, VIRTIO_INT_USED);
    assert(interrupts == 1);
    virtio_write(&d, 0x64, VIRTIO_INT_USED);
    virtio_raise(&d, VIRTIO_INT_USED);
    assert(interrupts == 2);

    // A driver that polls is not told of used buffers; the device can say that it needs no announcement either.
    virtio_write(&d, 0x64, VIRTIO_INT_USED);
    store(AVAIL, 1, 2);
    virtio_used(&d, 0);
    assert(interrupts == 2 && !d.pending);
    store(AVAIL, 0, 2);
    virtio_used(&d, 0);
    assert(interrupts == 3);
    virtio_announce(&d, 0, false);
    assert(load(memory + 0x2000, 2) == 1);
    virtio_announce(&d, 0, true);
    assert(load(memory + 0x2000, 2) == 0);

    // Everything a broken or hostile driver can point elsewhere.
    start(USED), describe(0, DATA, 16, 1, 0), offer(0, 0), broken();                 // a loop
    start(USED), describe(0, DATA, 16, 1, 8), offer(0, 0), broken();                 // next out of range
    start(USED), offer(0, 8), broken();                                             // head out of range
    start(USED), describe(0, GUEST + BYTES - 8, 9, 0, 0), offer(0, 0), broken();     // one byte past the region
    start(USED), describe(0, GUEST - 1, 1, 0, 0), offer(0, 0), broken();
    start(USED), describe(0, UINT64_MAX, 16, 0, 0), offer(0, 0), broken();
    start(USED), describe(0, DATA, 16, 4, 0), offer(0, 0), broken();                 // indirect, not offered
    start(USED), describe(0, DATA, 16, 0, 0), offer(8, 0), broken();                                             // more than the ring holds
    start(GUEST + BYTES - 8), describe(0, DATA, 16, 0, 0), offer(0, 0), broken();    // used ring outside
    start(USED);
    virtio_write(&d, 0x30, 1);
    virtio_write(&d, 0x44, 1);
    virtio_write(&d, 0x50, 1);
    assert(!notified && !d.queue[1].ready && !virtio_read(&d, 0x34, 4));
    virtio_write(&d, 0x50, 0);
    assert(notified == 1);

    // Nothing is taken before DRIVER_OK, and only the reset ends NEEDS_RESET.
    start(USED);
    describe(0, DATA, 16, 0, 0);
    offer(0, 0);
    d.status &= ~(uint32_t)VIRTIO_DRIVER_OK;
    assert(!virtio_take(&d, 0, b, &head));
    d.status |= VIRTIO_DRIVER_OK | VIRTIO_NEEDS_RESET;
    virtio_write(&d, 0x70, 7 | VIRTIO_FEATURES_OK);
    assert((d.status & VIRTIO_NEEDS_RESET) && !virtio_take(&d, 0, b, &head));

    // Configuration space ends where it ends.
    static const uint8_t config[6] = {1, 2, 3, 4, 5, 6};
    d.config = config;
    d.config_bytes = 6;
    assert(virtio_read(&d, 0x105, 1) == 6 && !virtio_read(&d, 0x104, 4) && !virtio_read(&d, 0x106, 1));

    static uint8_t tree[16384];
    assert(!guest_tree(tree, 512, 2048ull << 20, 4 << 20, 1, 4, 3, "x"));
    const uint32_t n = guest_tree(tree, sizeof tree, 2048ull << 20, 4 << 20, 0x53484d31, 4, 3, "console=hvc0");
    assert(n && n < sizeof tree);
    if (argc > 1) {
        FILE *f = fopen(argv[1], "wb");
        assert(f && fwrite(tree, 1, n, f) == n && !fclose(f));
    }
    free(memory);
    return 0;
}
