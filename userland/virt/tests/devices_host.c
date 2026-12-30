// SPDX-License-Identifier: BSD-2-Clause-Patent
// Devices.h against a hostile guest, with a disk of eight sectors and a network that this file plays.
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/uio.h>
#include <unistd.h>

#ifndef F_FULLFSYNC
#define F_FULLFSYNC F_GETFD
#endif
typedef int interface_ref, vmnet_return_t;
enum { VMNET_SUCCESS = 1000 };
struct vmpktdesc {
    size_t vm_pkt_size;
    struct iovec *vm_pkt_iov;
    uint32_t vm_pkt_iovcnt, vm_flags;
};
static vmnet_return_t vmnet_read(interface_ref, struct vmpktdesc *, int *);
static vmnet_return_t vmnet_write(interface_ref, struct vmpktdesc *, int *);
#include "Devices.h"

enum { GUEST = 0x90000000, BYTES = 0x40000, RING = 0x3000, DATA = 0x8000, MTU = 1500 };
static uint8_t *memory;
static struct region shared;
static struct device d;
static void interrupt(struct device *device) { (void)device; }

// The network: frames that wait, each filled with its number behind a header that vmnet left empty.
static uint8_t frame[4][8192];
static size_t frame_size[4];
static unsigned waiting, delivered, sent, calls;
static size_t sent_bytes;
static vmnet_return_t vmnet_read(interface_ref n, struct vmpktdesc *p, int *count)
{
    (void)n;
    int got = 0;
    assert(*count > 0 && (uint64_t)*count <= read_packets);
    for (; got < *count && delivered < waiting; ++got, ++delivered) {
        size_t done = 0;
        for (uint32_t i = 0; i < p[got].vm_pkt_iovcnt && done < frame_size[delivered]; ++i) {
            const size_t left = frame_size[delivered] - done, room = p[got].vm_pkt_iov[i].iov_len;
            memcpy(p[got].vm_pkt_iov[i].iov_base, frame[delivered] + done, room < left ? room : left);
            done += room < left ? room : left;
        }
        assert(done == frame_size[delivered]);   // each group holds the largest frame
        p[got].vm_pkt_size = done;
    }
    *count = got;
    return VMNET_SUCCESS;
}
static vmnet_return_t vmnet_write(interface_ref n, struct vmpktdesc *p, int *count)
{
    (void)n;
    assert(*count > 0 && (uint64_t)*count <= write_packets);
    ++calls;
    for (int i = 0; i < *count; ++i, ++sent) {
        size_t bytes = 0;
        for (uint32_t k = 0; k < p[i].vm_pkt_iovcnt; ++k)
            bytes += p[i].vm_pkt_iov[k].iov_len;
        assert(bytes == p[i].vm_pkt_size);
        sent_bytes += bytes;
    }
    return VMNET_SUCCESS;
}

static void store(uint32_t at, uint64_t v, unsigned n) { memcpy(memory + at, &v, n); }
static uint32_t ring(unsigned q) { return q * RING; }
static void describe(unsigned q, unsigned i, uint32_t at, uint32_t bytes, unsigned flags, unsigned next)
{
    store(ring(q) + 16 * i, GUEST + (uint64_t)at, 8);
    store(ring(q) + 16 * i + 8, bytes, 4);
    store(ring(q) + 16 * i + 12, flags, 2);
    store(ring(q) + 16 * i + 14, next, 2);
}
static void offer(unsigned q, unsigned slot, unsigned head)
{
    store(ring(q) + 0x1000 + 4 + 2 * slot, head, 2);
    store(ring(q) + 0x1000 + 2, slot + 1, 2);
}
static unsigned used(unsigned q) { return (unsigned)load(memory + ring(q) + 0x2002, 2); }
static uint32_t used_head(unsigned q, unsigned i) { return (uint32_t)load(memory + ring(q) + 0x2004 + 8 * i, 4); }
static uint32_t used_bytes(unsigned q, unsigned i) { return (uint32_t)load(memory + ring(q) + 0x2008 + 8 * i, 4); }
static void start(void)
{
    memset(memory, 0, BYTES);
    d = (struct device){.queues = 2, .shared = &shared, .interrupt = interrupt, .status = VIRTIO_DRIVER_OK};
    for (unsigned q = 0; q < 2; ++q)
        d.queue[q] = (struct queue){.desc = GUEST + ring(q), .avail = GUEST + ring(q) + 0x1000, .used = GUEST + ring(q) + 0x2000,
                                    .entries = VQ_ENTRIES, .ready = true};
    net_reset(&d);
    waiting = delivered = sent = calls = 0;
    read_packets = write_packets = VQ_ENTRIES;
    sent_bytes = 0;
}

// One disk request over header, data and status; the status byte, or 0xff when none was written.
static uint8_t request(unsigned kind, uint64_t sector, uint32_t bytes, bool into, uint32_t *written)
{
    uint8_t *header = memory + DATA, *status = header + 16;
    *status = 0xff;
    memset(header, 0, 16);
    memcpy(header, &(uint32_t){kind}, 4);
    memcpy(header + 8, &sector, 8);
    const struct buffer b[3] = {{header, 16, false}, {memory + DATA + 0x1000, bytes, into}, {status, 1, true}};
    *written = block_request(b, 3);
    return *status;
}
static void test_disk(void)
{
    enum { READ, WRITE, FLUSH = 4, GET_ID = 8, OK = 0, IOERR = 1, UNSUPPORTED = 2, SECTORS = 8 };
    char path[] = "/tmp/erhai-virt-disk.XXXXXX";
    uint8_t *data = memory + DATA + 0x1000;
    uint32_t n;
    disk = mkstemp(path);
    assert(disk >= 0 && !unlink(path) && !ftruncate(disk, SECTORS * SECTOR));
    block_config.sectors = SECTORS;
    memset(data, 0x5a, SECTOR);
    assert(request(WRITE, 7, SECTOR, false, &n) == OK && n == 1);
    memset(data, 0, 2 * SECTOR);
    assert(request(READ, 6, 2 * SECTOR, true, &n) == OK && n == 2 * SECTOR + 1 && !data[0] && data[SECTOR] == 0x5a);
    // Past the end, by one sector or by a number that wraps; not whole sectors; a direction that does not fit.
    assert(request(READ, 7, 2 * SECTOR, true, &n) == IOERR && n == 1);
    assert(request(WRITE, 8, SECTOR, false, &n) == IOERR);
    assert(request(WRITE, UINT64_MAX, SECTOR, false, &n) == IOERR);
    assert(request(WRITE, 1ull << 55, SECTOR, false, &n) == IOERR);
    assert(request(READ, 0, SECTOR - 1, true, &n) == IOERR);
    assert(request(READ, 0, SECTOR, false, &n) == IOERR && request(WRITE, 0, SECTOR, true, &n) == IOERR);
    assert(lseek(disk, 0, SEEK_END) == SECTORS * SECTOR);
    assert(request(FLUSH, 0, 0, false, &n) == OK && request(99, 0, 0, false, &n) == UNSUPPORTED);
    assert(request(GET_ID, 0, 20, true, &n) == OK && !strcmp((char *)data, "erhai-virt"));
    // A disk that turned out shorter than it was.
    assert(!ftruncate(disk, SECTOR) && request(READ, 0, 2 * SECTOR, true, &n) == IOERR && n == 1);
    // Through the queue: two requests, both handed back.
    start();
    *(uint32_t *)(void *)(memory + DATA) = FLUSH;
    describe(0, 0, DATA, 16, 1, 1);
    describe(0, 1, DATA + 16, 1, 2, 0);
    offer(0, 0, 0);
    offer(0, 1, 0);
    memory[DATA + 16] = 0xff;
    block_notify(&d, 0);
    assert(used(0) == 2 && used_bytes(0, 0) == 1 && memory[DATA + 16] == OK);
    // No room for a status, and no header.
    const struct buffer closed[2] = {{memory + DATA, 16, false}, {memory + DATA + 16, 1, false}};
    const struct buffer brief[2] = {{memory + DATA, 15, false}, {memory + DATA + 16, 1, true}};
    assert(!block_request(closed, 2) && !block_request(brief, 2) && !block_request(brief + 1, 1));
}

static void test_receive(void)
{
    // Frames of one, three and one buffers: they come out in order, and the buffers that stayed empty serve the next ones.
    start();
    frame_bytes = 4096 + NET_HEADER;
    packet_bytes = MTU;
    for (unsigned i = 0; i < 9; ++i) {
        describe(0, i, DATA + i * 0x800, 0x600, 2, 0);
        offer(0, i, i);
    }
    frame_size[0] = 100, frame_size[1] = 0x600 * 2 + 1, frame_size[2] = 60;
    for (unsigned i = 0; i < 3; ++i)
        memset(frame[i], 0, NET_HEADER), memset(frame[i] + NET_HEADER, 0x11 * (i + 1), sizeof frame[i] - NET_HEADER);
    waiting = 3;
    net_receive(&d);
    assert(delivered == 3 && used(0) == 5 && !(d.status & VIRTIO_NEEDS_RESET));
    unsigned at = 0;
    for (unsigned f = 0; f < 3; ++f) {
        const unsigned buffers = f == 1 ? 3 : 1;
        uint32_t total = 0;
        const uint8_t *first = memory + DATA + used_head(0, at) * 0x800;
        assert(load(first + 10, 2) == buffers && first[NET_HEADER] == 0x11 * (f + 1));
        for (unsigned i = 0; i < buffers; ++i, ++at)
            total += used_bytes(0, at);
        assert(total == frame_size[f]);
    }
    bool seen[9] = {false};
    for (unsigned i = 0; i < 5; ++i) {
        assert(!seen[used_head(0, i)]);   // no buffer comes back twice
        seen[used_head(0, i)] = true;
    }
    assert(empty == 4);
    // The reset drops what it held.
    net_reset(&d);
    assert(!empty);

    // No more than vmnet takes in one call.
    start();
    read_packets = 1;
    for (unsigned i = 0; i < 9; ++i) {
        describe(0, i, DATA + i * 0x800, 0x600, 2, 0);
        offer(0, i, i);
    }
    waiting = 3;
    net_receive(&d);
    assert(delivered == 3 && used(0) == 5);
    // A good buffer before a bad one: neither stays.
    start(), describe(0, 0, DATA, 0x600, 2, 0), describe(0, 1, DATA, 4, 2, 0), offer(0, 0, 0), offer(0, 1, 1), net_receive(&d);
    assert((d.status & VIRTIO_NEEDS_RESET) && !empty);
    // A chain, a buffer to read from, and one without room for the header.
    start(), describe(0, 0, DATA, 0x600, 3, 1), describe(0, 1, DATA, 0x600, 2, 0), offer(0, 0, 0), net_receive(&d);
    assert((d.status & VIRTIO_NEEDS_RESET) && !empty);
    start(), describe(0, 0, DATA, 0x600, 0, 0), offer(0, 0, 0), net_receive(&d);
    assert((d.status & VIRTIO_NEEDS_RESET) && !empty);
    start(), describe(0, 0, DATA, NET_HEADER - 1, 2, 0), offer(0, 0, 0), net_receive(&d);
    assert((d.status & VIRTIO_NEEDS_RESET) && !empty);
}
// The header for a large segment, split after `cut` bytes.
static void segment(bool v6, unsigned cut, uint8_t header[NET_HEADER])
{
    static uint8_t p[NET_HEADER + 4000];
    memset(p, 0, sizeof p);
    uint8_t *ip = p + NET_HEADER + 14;
    ip[-2] = v6 ? 0x86 : 0x08, ip[-1] = v6 ? 0xdd : 0;
    ip[0] = v6 ? 0x60 : 0x45;
    ip[v6 ? 6 : 9] = 6;
    ip[(v6 ? 40 : 20) + 12] = 8 << 4;   // 32 bytes of TCP header
    struct iovec part[2] = {{p, cut}, {p + cut, sizeof p - cut}};
    const struct vmpktdesc packet = {.vm_pkt_size = sizeof p, .vm_pkt_iov = part, .vm_pkt_iovcnt = 2};
    packet_bytes = MTU;
    net_describe(&packet, 2);
    memcpy(header, p, NET_HEADER);
}
static void test_describe(void)
{
    uint8_t h[NET_HEADER];
    for (unsigned cut = NET_HEADER; cut < 120; ++cut) {
        segment(false, cut, h);
        assert(h[1] == 1 && load(h + 2, 2) == 14 + 20 + 32 && load(h + 4, 2) == MTU - 52 && load(h + 10, 2) == 2);
        segment(true, cut, h);
        assert(h[1] == 4 && load(h + 2, 2) == 14 + 40 + 32 && load(h + 4, 2) == MTU - 72);
    }
}
static void test_send(void)
{
    start();
    frame_bytes = 4096 + NET_HEADER;
    describe(1, 0, DATA, NET_HEADER, 1, 1);
    describe(1, 1, DATA + 0x800, 1000, 0, 0);
    describe(1, 2, DATA + 0x1000, 60 + NET_HEADER, 0, 0);
    offer(1, 0, 0);
    offer(1, 1, 2);
    net_send(&d);
    assert(sent == 2 && sent_bytes == 1060 + 2 * NET_HEADER && used(1) == 2 && used_head(1, 0) == 0 && used_head(1, 1) == 2);
    // More buffers than one batch holds: three chains of 200, sent in two calls; and no more packets in a call than vmnet takes.
    start();
    for (unsigned i = 0; i < 200; ++i)
        describe(1, i, DATA + 16 * i, 16, i < 199, i + 1);
    for (unsigned i = 0; i < 3; ++i)
        offer(1, i, 0);
    net_send(&d);
    assert(sent == 3 && calls == 2 && sent_bytes == 3 * 3200 && used(1) == 3);
    start();
    write_packets = 1;
    describe(1, 0, DATA, 100, 0, 0);
    for (unsigned i = 0; i < 3; ++i)
        offer(1, i, 0);
    net_send(&d);
    assert(sent == 3 && calls == 3 && used(1) == 3);
    // Only a header, more than the largest frame, and a buffer that is not to be read.
    start(), describe(1, 0, DATA, NET_HEADER, 0, 0), offer(1, 0, 0), net_send(&d);
    assert((d.status & VIRTIO_NEEDS_RESET) && !sent);
    start(), describe(1, 0, DATA, (uint32_t)frame_bytes + 1, 0, 0), offer(1, 0, 0), net_send(&d);
    assert((d.status & VIRTIO_NEEDS_RESET) && !sent);
    start(), describe(1, 0, DATA, 100, 2, 0), offer(1, 0, 0), net_send(&d);
    assert((d.status & VIRTIO_NEEDS_RESET) && !sent);
}

int main(void)
{
    memory = malloc(BYTES);
    shared = (struct region){memory, GUEST, BYTES};
    test_disk();
    test_receive();
    test_describe();
    test_send();
    free(memory);
    return 0;
}
