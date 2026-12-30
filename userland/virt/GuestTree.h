// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, UniXNU-Gunyah contributors (adapted from TongHuaQWQ/UniXNU-Gunyah 2ee68bdc, vmm/uke_fdt.h)
// The guest's device tree: what Linux reads, and the gunyah-vm-config node from which the resource manager builds the machine. It
// fills in the interrupt controller and the doorbells itself.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define GUEST_RAM 0x80000000ull
#define GUEST_UART 0x09000000ull      // transmit only, for the kernel's earlycon
#define GUEST_VIRTIO 0x0a000000ull    // one page per device
#define GUEST_VIRTIO_SPI 16u          // of the first device
#define GUEST_BELL 10u                // doorbell label of the first device

struct tree {
    uint8_t *at;
    uint32_t cap, bytes, names;
    char strings[1024];
};
static inline void tree_word(struct tree *t, uint32_t v)
{
    if (t->bytes + 4 <= t->cap)
        for (int i = 0; i < 4; ++i)
            t->at[t->bytes + i] = (uint8_t)(v >> (24 - 8 * i));
    t->bytes += 4;
}
static inline void tree_raw(struct tree *t, const void *p, uint32_t n)
{
    const uint32_t padded = (n + 3) & ~3u;
    if (t->bytes + padded <= t->cap) {
        memset(t->at + t->bytes, 0, padded);
        memcpy(t->at + t->bytes, p, n);
    }
    t->bytes += padded;
}
static inline void tree_open(struct tree *t, const char *name)
{
    tree_word(t, 1);
    tree_raw(t, name, (uint32_t)strlen(name) + 1);
}
static inline void tree_close(struct tree *t) { tree_word(t, 2); }
static inline void tree_name(struct tree *t, const char *name, uint32_t bytes)
{
    uint32_t at = 0;
    while (at < t->names && strcmp(t->strings + at, name))
        at += (uint32_t)strlen(t->strings + at) + 1;
    if (at == t->names) {
        const uint32_t n = (uint32_t)strlen(name) + 1;
        if (at + n > sizeof t->strings) {
            t->bytes = t->cap + 1;
            return;
        }
        memcpy(t->strings + at, name, n);
        t->names += n;
    }
    tree_word(t, 3);
    tree_word(t, bytes);
    tree_word(t, at);
}
static inline void tree_string(struct tree *t, const char *name, const char *value)
{
    tree_name(t, name, (uint32_t)strlen(value) + 1);
    tree_raw(t, value, (uint32_t)strlen(value) + 1);
}
static inline void tree_cells(struct tree *t, const char *name, const uint32_t *cells, uint32_t n)
{
    tree_name(t, name, n * 4);
    for (uint32_t i = 0; i < n; ++i)
        tree_word(t, cells[i]);
}
#define CELLS(t, name, ...) \
    tree_cells(t, name, (const uint32_t[]){__VA_ARGS__}, sizeof((const uint32_t[]){__VA_ARGS__}) / 4)
#define FLAG(t, name) tree_name(t, name, 0)
#define WIDE(v) (uint32_t)((uint64_t)(v) >> 32), (uint32_t)(v)

// The bytes written, or 0 when they do not fit.
static inline uint32_t guest_tree(uint8_t *out, uint32_t cap, uint64_t ram, uint64_t pool, uint32_t pool_label, unsigned cpus,
                                  unsigned devices, const char *command)
{
    enum { gic = 1, bounce = 2, header = 40, reserve = 16 };
    struct tree t = {.at = out, .cap = cap, .bytes = header + reserve};
    char name[48];
    if (cap < header + reserve)
        return 0;
    memset(out, 0, header + reserve);
    tree_open(&t, "");
    CELLS(&t, "#address-cells", 2);
    CELLS(&t, "#size-cells", 2);
    CELLS(&t, "interrupt-parent", gic);
    tree_string(&t, "compatible", "linux,dummy-virt");
    tree_open(&t, "memory");   // by this name the resource manager finds it
    tree_string(&t, "device_type", "memory");
    CELLS(&t, "reg", WIDE(GUEST_RAM), WIDE(ram));
    tree_close(&t);
    tree_open(&t, "chosen");
    tree_string(&t, "bootargs", command);
    tree_close(&t);
    tree_open(&t, "interrupt-controller");
    tree_string(&t, "compatible", "arm,gic-v3");
    FLAG(&t, "interrupt-controller");
    CELLS(&t, "#interrupt-cells", 3);
    CELLS(&t, "#address-cells", 0);
    CELLS(&t, "phandle", gic);
    tree_close(&t);
    tree_open(&t, "cpus");
    CELLS(&t, "#address-cells", 1);
    CELLS(&t, "#size-cells", 0);
    for (unsigned i = 0; i < cpus; ++i) {
        snprintf(name, sizeof name, "cpu@%u", i);
        tree_open(&t, name);
        tree_string(&t, "device_type", "cpu");
        tree_string(&t, "compatible", "arm,armv8");
        tree_string(&t, "enable-method", "psci");
        CELLS(&t, "reg", i);
        tree_close(&t);
    }
    tree_close(&t);
    tree_open(&t, "timer");
    tree_string(&t, "compatible", "arm,armv8-timer");
    CELLS(&t, "interrupts", 1, 13, 0xf04, 1, 14, 0xf04, 1, 11, 0xf04, 1, 10, 0xf04);
    FLAG(&t, "always-on");
    tree_close(&t);
    tree_open(&t, "psci");
    tree_string(&t, "compatible", "arm,psci-1.0");
    tree_string(&t, "method", "hvc");
    tree_close(&t);
    for (unsigned i = 0; i < devices; ++i) {
        const uint64_t base = GUEST_VIRTIO + i * 0x1000ull;
        snprintf(name, sizeof name, "virtio_mmio@%llx", (unsigned long long)base);
        tree_open(&t, name);
        tree_string(&t, "compatible", "virtio,mmio");
        CELLS(&t, "reg", WIDE(base), WIDE(0x1000));
        CELLS(&t, "interrupts", 0, GUEST_VIRTIO_SPI + i, 1);
        CELLS(&t, "memory-region", bounce);
        FLAG(&t, "dma-coherent");
        tree_close(&t);
    }
    tree_open(&t, "reserved-memory");
    CELLS(&t, "#address-cells", 2);
    CELLS(&t, "#size-cells", 2);
    FLAG(&t, "ranges");
    snprintf(name, sizeof name, "shm@%llx", (unsigned long long)(GUEST_RAM + ram));
    tree_open(&t, name);
    tree_string(&t, "compatible", "restricted-dma-pool");
    CELLS(&t, "reg", WIDE(GUEST_RAM + ram), WIDE(pool));
    CELLS(&t, "qcom,label", pool_label);
    CELLS(&t, "phandle", bounce);
    tree_close(&t);
    tree_close(&t);
    tree_open(&t, "gunyah-vm-config");
    tree_string(&t, "image-name", "erhai-virt");
    tree_string(&t, "vm-type", "aarch64-guest");
    tree_string(&t, "os-type", "linux");
    CELLS(&t, "kernel-entry-offset", 0, 0);
    tree_open(&t, "memory");
    CELLS(&t, "#address-cells", 2);
    CELLS(&t, "#size-cells", 2);
    CELLS(&t, "base-address", WIDE(GUEST_RAM));
    CELLS(&t, "size-min", WIDE(ram));
    CELLS(&t, "size-max", WIDE(ram));
    tree_close(&t);
    tree_open(&t, "interrupts");
    CELLS(&t, "config", gic);
    tree_close(&t);
    tree_open(&t, "vcpus");
    tree_string(&t, "affinity", "proxy");
    tree_string(&t, "config", "/cpus");
    CELLS(&t, "sched-timeslice", 5000);
    CELLS(&t, "sched-priority", 0xffffffff);
    tree_close(&t);
    tree_open(&t, "vdevices");
    tree_string(&t, "generate", "/hypervisor");
    for (unsigned i = 0; i < devices; ++i) {
        snprintf(name, sizeof name, "bell-%u", GUEST_BELL + i);
        tree_open(&t, name);
        tree_string(&t, "vdevice-type", "doorbell");
        snprintf(name, sizeof name, "/hypervisor/bell-%u", GUEST_BELL + i);
        tree_string(&t, "generate", name);
        CELLS(&t, "label", GUEST_BELL + i);
        FLAG(&t, "peer-default");
        FLAG(&t, "source-can-clear");
        CELLS(&t, "interrupts", 0, GUEST_VIRTIO_SPI + i, 1);
        tree_close(&t);
    }
    tree_close(&t);
    tree_close(&t);
    tree_close(&t);
    tree_word(&t, 9);
    const uint32_t structure = t.bytes - header - reserve, strings = t.bytes;
    tree_raw(&t, t.strings, t.names);
    if (t.bytes > cap)
        return 0;
    const uint32_t total = t.bytes;
    t.bytes = 0;
    const uint32_t words[] = {0xd00dfeed, total, header + reserve, strings, header, 17, 16, 0, t.names, structure};
    for (unsigned i = 0; i < sizeof words / sizeof *words; ++i)
        tree_word(&t, words[i]);
    return total;
}
