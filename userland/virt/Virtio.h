// SPDX-License-Identifier: BSD-2-Clause-Patent
// Virtio 1.x over MMIO with split rings (virtio 1.2, sections 2.7 and 4.2). The guest owns the rings and may write anything there:
// every index, address and length is checked here, against the one region the guest shares.
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { VIRTIO_NET = 1, VIRTIO_BLOCK = 2, VIRTIO_CONSOLE = 3 };
enum { VQ_ENTRIES = 256 };   // a power of two (2.7); a disk request of almost 1 MiB in single pages fills one queue

struct region {
    uint8_t *at;
    uint64_t guest, bytes;
};
struct buffer {
    uint8_t *at;
    uint32_t bytes;
    bool write;   // for the device to fill
};
struct queue {
    uint64_t desc, avail, used;
    uint32_t entries;
    uint16_t taken, done;
    bool ready;
};
struct device {
    unsigned type, queues;
    uint64_t features, needed;   // offered; and those of them without which the device does not work
    const uint8_t *config;
    unsigned config_bytes;
    const struct region *shared;
    void (*notify)(struct device *, unsigned queue);
    void (*interrupt)(struct device *);
    void (*reset)(struct device *);   // may be null
    // the guest's side
    struct queue queue[2];
    uint64_t accepted;
    uint32_t features_page, accepted_page, selected;
    _Atomic uint32_t status, pending;   // the queues of a device may be served by different threads
};
enum { VIRTIO_DRIVER_OK = 4, VIRTIO_FEATURES_OK = 8, VIRTIO_NEEDS_RESET = 64 };
enum { VIRTIO_INT_USED = 1, VIRTIO_INT_CONFIG = 2 };
enum { VIRTIO_NOTIFY = 0x50, VIRTIO_INTERRUPT_STATUS = 0x60, VIRTIO_INTERRUPT_ACK = 0x64 };   // registers
#define VIRTIO_REQUIRED (3ull << 32)   // VERSION_1 and ACCESS_PLATFORM: all DMA stays in the shared region

static inline uint8_t *region_at(const struct region *r, uint64_t guest, uint64_t bytes)
{
    const uint64_t offset = guest - r->guest;
    return guest >= r->guest && offset <= r->bytes && bytes <= r->bytes - offset ? r->at + offset : NULL;
}
static inline uint64_t load(const void *p, unsigned n)
{
    uint64_t v = 0;
    memcpy(&v, p, n);
    return v;
}
static inline void virtio_raise(struct device *d, uint32_t bits)
{
    // The guest acknowledges before it looks at the rings: while a bit is still set, it will find what is there now.
    if (!(atomic_fetch_or(&d->pending, bits) & bits))
        d->interrupt(d);
}
// The driver broke the protocol: stop until it resets the device.
static inline void virtio_broken(struct device *d)
{
    d->status |= VIRTIO_NEEDS_RESET;
    virtio_raise(d, VIRTIO_INT_CONFIG);
}
// The next chain of a queue: its buffers, or 0 when there is none.
static inline unsigned virtio_take(struct device *d, unsigned index, struct buffer b[VQ_ENTRIES], uint16_t *head)
{
    struct queue *q = &d->queue[index];
    if (!q->ready || !(d->status & VIRTIO_DRIVER_OK) || (d->status & VIRTIO_NEEDS_RESET))
        return 0;
    const uint8_t *avail = region_at(d->shared, q->avail, 6 + 2ull * q->entries);
    const uint8_t *desc = region_at(d->shared, q->desc, 16ull * q->entries);
    if (!avail || !desc || !region_at(d->shared, q->used, 6 + 8ull * q->entries))
        goto broken;
    const uint16_t waiting = (uint16_t)(load(avail + 2, 2) - q->taken);
    if (!waiting)
        return 0;
    if (waiting > q->entries)
        goto broken;
    atomic_thread_fence(memory_order_acquire);
    uint16_t at = *head = (uint16_t)load(avail + 4 + 2 * (q->taken % q->entries), 2);
    for (unsigned n = 0; n < q->entries; ++n) {
        uint8_t copy[16];
        if (at >= q->entries)
            goto broken;
        memcpy(copy, desc + 16 * at, sizeof copy);
        const uint32_t bytes = (uint32_t)load(copy + 8, 4), flags = (uint32_t)load(copy + 12, 2);
        b[n] = (struct buffer){region_at(d->shared, load(copy, 8), bytes), bytes, flags & 2};
        if (!b[n].at || flags & ~3u)
            goto broken;
        if (!(flags & 1)) {
            ++q->taken;
            return n + 1;
        }
        at = (uint16_t)load(copy + 14, 2);
    }
broken:
    virtio_broken(d);
    return 0;
}
// Hands a chain back, but the driver sees it only once it is published: what belongs together comes at once.
static inline void virtio_put(struct device *d, unsigned index, uint16_t head, uint32_t written)
{
    struct queue *q = &d->queue[index];
    uint8_t *used = region_at(d->shared, q->used, 6 + 8ull * q->entries);
    const uint32_t entry[2] = {head, written};
    memcpy(used + 4 + 8 * (q->done++ % q->entries), entry, sizeof entry);
}
static inline void virtio_publish(struct device *d, unsigned index)
{
    const struct queue *q = &d->queue[index];
    atomic_thread_fence(memory_order_release);
    memcpy(region_at(d->shared, q->used + 2, 2), &q->done, 2);
}
static inline void virtio_give(struct device *d, unsigned index, uint16_t head, uint32_t written)
{
    virtio_put(d, index, head, written);
    virtio_publish(d, index);
}
// Tells the driver that a queue has used buffers, unless it polls and asked not to be told (2.7.7).
static inline void virtio_used(struct device *d, unsigned index)
{
    const uint8_t *avail = region_at(d->shared, d->queue[index].avail, 2);
    atomic_thread_fence(memory_order_seq_cst);   // the used index is out before the flag is read
    if (avail && !(load(avail, 2) & 1))
        virtio_raise(d, VIRTIO_INT_USED);
}
// Whether the driver is to announce new buffers of a queue (2.7.10). After turning it on, look at the queue once more.
static inline void virtio_announce(struct device *d, unsigned index, bool on)
{
    uint8_t *used = region_at(d->shared, d->queue[index].used, 2);
    const uint16_t flags = on ? 0 : 1;
    if (used && d->queue[index].ready)
        memcpy(used, &flags, sizeof flags);
    atomic_thread_fence(memory_order_seq_cst);
}
// Copies a packet or characters into the device-writable buffers of a chain; the bytes that found room.
static inline uint32_t virtio_fill(const struct buffer *b, unsigned n, const uint8_t *from, uint32_t bytes)
{
    uint32_t done = 0;
    for (unsigned i = 0; i < n && done < bytes; ++i) {
        const uint32_t part = b[i].bytes < bytes - done ? b[i].bytes : bytes - done;
        if (!b[i].write)
            break;
        memcpy(b[i].at, from + done, part);
        done += part;
    }
    return done;
}

static inline uint64_t virtio_read(struct device *d, uint32_t at, unsigned width)
{
    const struct queue *q = d->selected < d->queues ? &d->queue[d->selected] : NULL;
    if (at >= 0x100) {
        at -= 0x100;
        return width <= 8 && at < d->config_bytes && width <= d->config_bytes - at ? load(d->config + at, width) : 0;
    }
    switch (at) {
    case 0x00: return 0x74726976;   // "virt"
    case 0x04: return 2;
    case 0x08: return d->type;
    case 0x10: return d->features_page < 2 ? (uint32_t)((d->features | VIRTIO_REQUIRED) >> 32 * d->features_page) : 0;
    case 0x34: return q ? VQ_ENTRIES : 0;
    case 0x44: return q && q->ready;
    case VIRTIO_INTERRUPT_STATUS: return d->pending;
    case 0x70: return d->status;
    }
    return 0;
}
static inline void virtio_write(struct device *d, uint32_t at, uint32_t v)
{
    struct queue *q = d->selected < d->queues ? &d->queue[d->selected] : NULL;
    uint64_t *address = NULL;
    switch (at) {
    case 0x14: d->features_page = v; return;
    case 0x20:
        if (d->accepted_page < 2 && !(d->status & VIRTIO_FEATURES_OK)) {
            const unsigned shift = 32 * d->accepted_page;
            d->accepted = (d->accepted & ~(0xffffffffull << shift)) | (uint64_t)v << shift;
        }
        return;
    case 0x24: d->accepted_page = v; return;
    case 0x30: d->selected = v; return;
    case 0x38:
        if (q && !q->ready && v && v <= VQ_ENTRIES && !(v & (v - 1)))
            q->entries = v;
        return;
    case 0x44:
        if (q && v && q->entries)
            q->ready = true;   // until the reset: a device may still hold buffers of the queue
        return;
    case VIRTIO_NOTIFY:
        if (v < d->queues)
            d->notify(d, v);
        return;
    case VIRTIO_INTERRUPT_ACK: d->pending &= ~v; return;
    case 0x70:
        if (!v) {
            memset(d->queue, 0, sizeof d->queue);
            d->accepted = d->features_page = d->accepted_page = d->selected = 0;
            d->status = d->pending = 0;
            if (d->reset)
                d->reset(d);
            return;
        }
        if ((v & VIRTIO_FEATURES_OK) && (~d->accepted & (d->needed | VIRTIO_REQUIRED) ||
                                         d->accepted & ~(d->features | VIRTIO_REQUIRED)))
            v &= ~(uint32_t)VIRTIO_FEATURES_OK;
        d->status = v | (d->status & VIRTIO_NEEDS_RESET);
        return;
    case 0x80: case 0x84: address = q ? &q->desc : NULL; break;
    case 0x90: case 0x94: address = q ? &q->avail : NULL; break;
    case 0xa0: case 0xa4: address = q ? &q->used : NULL; break;
    }
    if (address && !q->ready)
        *address = at & 4 ? (*address & 0xffffffff) | (uint64_t)v << 32 : (*address & ~0xffffffffull) | v;
}
