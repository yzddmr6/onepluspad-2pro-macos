// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the disk and the network do with the guest's buffers. The includer has vmnet's packet calls, which the host test replaces.
#pragma once
#include <fcntl.h>
#include <sys/uio.h>

#include "Virtio.h"

enum { SECTOR = 512, NET_HEADER = 12 };   // virtio_net_hdr_v1

static int disk = -1;
static interface_ref network;
static uint64_t frame_bytes, packet_bytes;   // the largest frame, with its virtio_net_hdr; the MTU
static uint64_t read_packets, write_packets;   // the most that vmnet takes in one call
static struct {
    uint64_t sectors;
    uint32_t size_max, seg_max;
} __attribute__((packed)) block_config = {.seg_max = VQ_ENTRIES - 2};

static uint32_t block_request(const struct buffer *b, unsigned n)
{
    enum { READ = 0, WRITE = 1, FLUSH = 4, GET_ID = 8, OK = 0, IOERR = 1, UNSUPPORTED = 2 };
    struct buffer status = b[n - 1];
    uint32_t written = 1;
    if (!status.write || !status.bytes || n < 2 || b[0].write || b[0].bytes != 16)
        return 0;
    const uint64_t kind = load(b[0].at, 4), sector = load(b[0].at + 8, 8);
    uint8_t result = OK;
    if (kind == READ || kind == WRITE) {
        struct iovec parts[VQ_ENTRIES];
        uint64_t bytes = 0;
        for (unsigned i = 1; i < n - 1; ++i) {
            if (b[i].write != (kind == READ))
                result = IOERR;
            parts[i - 1] = (struct iovec){b[i].at, b[i].bytes};
            bytes += b[i].bytes;
        }
        if (sector > block_config.sectors || bytes % SECTOR || bytes / SECTOR > block_config.sectors - sector)
            result = IOERR;
        const off_t at = (off_t)(sector * SECTOR);
        if (result == OK && bytes) {
            const ssize_t moved = kind == READ ? preadv(disk, parts, (int)n - 2, at) : pwritev(disk, parts, (int)n - 2, at);
            if (moved != (ssize_t)bytes)
                result = IOERR;
        }
        if (kind == READ && result == OK)
            written += (uint32_t)bytes;
    } else if (kind == FLUSH) {
        if (fcntl(disk, F_FULLFSYNC))
            result = IOERR;
    } else if (kind == GET_ID) {
        written += virtio_fill(b + 1, n - 2, (const uint8_t *)"erhai-virt", sizeof "erhai-virt");
    } else {
        result = UNSUPPORTED;
    }
    *status.at = result;
    return written;
}
static void block_notify(struct device *d, unsigned queue)
{
    struct buffer b[VQ_ENTRIES];
    uint16_t head;
    unsigned n;
    bool any = false;
    while ((n = virtio_take(d, queue, b, &head))) {
        virtio_give(d, queue, head, block_request(b, n));
        any = true;
    }
    if (any)
        virtio_used(d, queue);
}

// Frames go between vmnet and the guest's buffers without a copy, each behind the virtio_net_hdr that both sides speak.
struct batch {
    struct vmpktdesc packet[VQ_ENTRIES];
    struct iovec part[2 * VQ_ENTRIES];
    uint16_t head[2 * VQ_ENTRIES];   // of each packet to send; of each part to receive into
    unsigned packets;
};
static struct batch incoming, outgoing;   // each under the lock of its direction
static unsigned empty;   // the buffers in incoming.part, with their heads, that wait for frames

// vmnet hands over TCP segments that are larger than the network's packets without saying so in the header, as virtio 1.2 (5.1.6.4)
// asks for: Linux then takes the whole for one segment and misjudges the connection ("suspect GRO implementation").
static void net_describe(const struct vmpktdesc *p, unsigned buffers)
{
    enum { ETHERNET = 14, IPV6_HEADER = 40, TCP = 6, GSO_TCPV4 = 1, GSO_TCPV6 = 4 };
    uint8_t h[NET_HEADER + ETHERNET + 60 + 20] = {0};
    uint8_t *header = p->vm_pkt_iov[0].iov_base;   // net_receive() saw to it that it holds a header
    header[10] = (uint8_t)buffers;
    header[11] = (uint8_t)(buffers >> 8);
    if (header[1] || p->vm_pkt_size <= NET_HEADER + ETHERNET + packet_bytes)
        return;
    size_t have = 0;
    for (unsigned i = 0; have < sizeof h; ++i) {   // the packet is longer than h
        const size_t part = p->vm_pkt_iov[i].iov_len < sizeof h - have ? p->vm_pkt_iov[i].iov_len : sizeof h - have;
        memcpy(h + have, p->vm_pkt_iov[i].iov_base, part);
        have += part;
    }
    const uint8_t *ip = h + NET_HEADER + ETHERNET;
    const bool v4 = ip[-2] == 0x08 && ip[-1] == 0x00 && ip[9] == TCP, v6 = ip[-2] == 0x86 && ip[-1] == 0xdd && ip[6] == TCP;
    const unsigned ip_bytes = v4 ? 4 * (ip[0] & 15) : IPV6_HEADER;
    if (!(v4 || v6) || ip_bytes < 20)
        return;
    const unsigned headers = ip_bytes + 4 * (ip[ip_bytes + 12] >> 4), segment = (unsigned)packet_bytes - headers;
    const uint8_t gso[5] = {v4 ? GSO_TCPV4 : GSO_TCPV6, (uint8_t)(ETHERNET + headers), 0, (uint8_t)segment, (uint8_t)(segment >> 8)};
    memcpy(header + 1, gso, sizeof gso);
}
// Collects the guest's empty buffers, and groups them so that each group holds the largest frame.
static void net_offer(struct device *d)
{
    struct batch *a = &incoming;
    struct buffer b[VQ_ENTRIES];
    unsigned n;
    while (empty < VQ_ENTRIES && (n = virtio_take(d, 0, b, &a->head[empty]))) {
        if (n != 1 || !b[0].write || b[0].bytes < NET_HEADER) {   // with VIRTIO_NET_F_MRG_RXBUF there is no use for a chain
            virtio_broken(d);
            empty = 0;
            break;
        }
        a->part[empty++] = (struct iovec){b[0].at, b[0].bytes};
    }
    a->packets = 0;
    for (unsigned i = 0, first = 0, bytes = 0; i < empty && a->packets < read_packets; ++i) {
        bytes += (unsigned)a->part[i].iov_len;
        if (bytes >= frame_bytes) {
            a->packet[a->packets++] = (struct vmpktdesc){.vm_pkt_size = bytes, .vm_pkt_iov = &a->part[first], .vm_pkt_iovcnt = i + 1 - first};
            first = i + 1;
            bytes = 0;
        }
    }
}
static void net_receive(struct device *d)
{
    struct batch *a = &incoming;
    bool announced = false;
    for (;;) {
        net_offer(d);
        int got = (int)a->packets;
        if (!got) {
            if (announced)
                return;   // what is still to come waits in vmnet for the guest's next buffers
            virtio_announce(d, 0, announced = true);
            continue;
        }
        if (announced)
            virtio_announce(d, 0, announced = false);
        if (vmnet_read(network, a->packet, &got) != VMNET_SUCCESS)
            got = 0;
        unsigned left = 0, at = 0;   // the buffers that stay empty move to the front
        for (int i = 0; i < got; ++i) {
            const struct vmpktdesc *p = &a->packet[i];
            const unsigned first = (unsigned)(p->vm_pkt_iov - a->part);
            unsigned used = 0;
            for (size_t bytes = p->vm_pkt_size; bytes && used < p->vm_pkt_iovcnt; ++used) {
                const size_t part = a->part[first + used].iov_len < bytes ? a->part[first + used].iov_len : bytes;
                virtio_put(d, 0, a->head[first + used], (uint32_t)part);
                bytes -= part;
            }
            net_describe(p, used);
            for (at = first + used; at < first + p->vm_pkt_iovcnt; ++at, ++left) {
                a->part[left] = a->part[at];
                a->head[left] = a->head[at];
            }
        }
        for (; at < empty; ++at, ++left) {
            a->part[left] = a->part[at];
            a->head[left] = a->head[at];
        }
        empty = left;
        if (!got) {
            virtio_announce(d, 0, false);   // the next frame finds buffers
            return;
        }
        virtio_publish(d, 0);
        virtio_used(d, 0);
    }
}
static void net_send(struct device *d)
{
    struct batch *a = &outgoing;
    struct buffer b[VQ_ENTRIES];
    for (bool announced = true;;) {
        unsigned n, parts = 0;
        a->packets = 0;
        while (a->packets < VQ_ENTRIES && a->packets < write_packets && (n = virtio_take(d, 1, b, &a->head[a->packets]))) {
            if (n > 2 * VQ_ENTRIES - parts) {
                --d->queue[1].taken;
                break;
            }
            struct vmpktdesc *p = &a->packet[a->packets];
            *p = (struct vmpktdesc){.vm_pkt_iov = &a->part[parts], .vm_pkt_iovcnt = n};
            for (unsigned i = 0; i < n; ++i) {
                if (b[i].write)
                    p->vm_pkt_size = SIZE_MAX / 2;   // not for the device to read
                a->part[parts++] = (struct iovec){b[i].at, b[i].bytes};
                p->vm_pkt_size += b[i].bytes;
            }
            if (p->vm_pkt_size <= NET_HEADER || p->vm_pkt_size > frame_bytes) {
                virtio_broken(d);
                return;
            }
            ++a->packets;
        }
        int sent = (int)a->packets;
        if (!sent) {
            if (announced)
                return;
            virtio_announce(d, 1, announced = true);
            continue;
        }
        if (announced)
            virtio_announce(d, 1, announced = false);
        vmnet_write(network, a->packet, &sent);   // what finds no room is lost, as on any network
        for (unsigned i = 0; i < a->packets; ++i)
            virtio_put(d, 1, a->head[i], 0);
        virtio_publish(d, 1);
        virtio_used(d, 1);
    }
}
static void net_reset(struct device *d)
{
    (void)d;
    empty = 0;
}
