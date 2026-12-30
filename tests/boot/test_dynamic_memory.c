// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan harness for boot/darwin/ErhaiMemoryFdt.c and
// boot/darwin/DarwinBundle.c (darwin_adt_set_chosen_property).
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t  UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef size_t   UINTN;
typedef char     CHAR8;
typedef bool     BOOLEAN;
typedef void     VOID;
#define TRUE  true
#define FALSE false

#ifndef DARWIN_IDENTITY_HOST_TEST
#define DARWIN_IDENTITY_HOST_TEST
#endif
#include "DarwinBundle.h"
#include "ErhaiMemoryFdt.h"
#include "ErhaiBoardReserved.h"

static uint8_t *read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t *buf = malloc((size_t)n + 1U);
    if (!buf) { fclose(f); return NULL; }
    if (n > 0 && fread(buf, 1U, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *out_len = (size_t)n;
    return buf;
}

static void print_ranges(const char *label, const struct em_range *arr, em_u32 n)
{
    printf("  \"%s\": [", label);
    for (em_u32 i = 0; i < n; ++i) {
        if (i) printf(", ");
        printf("[%llu, %llu]", (unsigned long long)arr[i].start, (unsigned long long)arr[i].end);
    }
    printf("]");
}

static int cmd_parse(const char *dtb_path, const char *base_path)
{
    size_t dtb_len = 0;
    uint8_t *dtb = read_file(dtb_path, &dtb_len);
    if (!dtb) {
        fprintf(stderr, "cannot read %s\n", dtb_path);
        return 2;
    }

    struct em_memory_layout layout;
    if (!em_parse_fdt(dtb, dtb_len, kErhaiBoardReserved, ERHAI_BOARD_RESERVED_COUNT, &layout)) {
        free(dtb);
        printf("{\"ok\": false}\n");
        return 0;
    }

    // Load base regions from text file: "<start_hex> <end_hex> <kind> <index>" per line.
    struct em_base_region base[128];
    em_u32 base_n = 0;
    if (base_path) {
        FILE *bf = fopen(base_path, "r");
        if (!bf) { free(dtb); return 2; }
        unsigned long long s, e;
        unsigned k, idx;
        while (base_n < 128U && fscanf(bf, "%llx %llx %u %u", &s, &e, &k, &idx) == 4) {
            base[base_n].start = s;
            base[base_n].end = e;
            base[base_n].kind = k;
            base[base_n].base_index = idx;
            ++base_n;
        }
        fclose(bf);
    }

    struct em_fd_plan plan;
    int plan_ok = 0;
    if (base_n > 0U) {
        plan_ok = em_build_fd_plan(&layout, base, base_n,
                                   ERHAI_RAMOOPS_BASE, ERHAI_RAMOOPS_BASE + ERHAI_RAMOOPS_SIZE, &plan);
    }

    printf("{\n  \"ok\": true,\n");
    printf("  \"dram_base\": %llu,\n  \"dram_size\": %llu,\n",
           (unsigned long long)layout.dram_base, (unsigned long long)layout.dram_size);
    printf("  \"main_base\": %llu,\n  \"main_span\": %llu,\n  \"main_usable\": %llu,\n",
           (unsigned long long)layout.main_base, (unsigned long long)layout.main_span,
           (unsigned long long)layout.main_usable);
    print_ranges("banks", layout.banks, layout.bank_count); printf(",\n");
    print_ranges("main", layout.main, layout.main_count); printf(",\n");
    print_ranges("excluded", layout.excluded, layout.excluded_count); printf(",\n");
    print_ranges("outside", layout.outside, layout.outside_count);
    if (base_n > 0U) {
        printf(",\n  \"plan_ok\": %s", plan_ok ? "true" : "false");
        if (plan_ok) {
            printf(",\n  \"outside_eligible\": [");
            for (em_u32 i = 0; i < plan.eligible_count; ++i) {
                if (i) printf(", ");
                printf("[%llu, %llu]",
                       (unsigned long long)plan.outside_eligible[i].base,
                       (unsigned long long)(plan.outside_eligible[i].base + plan.outside_eligible[i].size));
            }
            printf("],\n  \"fd_rows\": [");
            for (em_u32 i = 0; i < plan.entry_count; ++i) {
                if (i) printf(", ");
                printf("[%llu, %llu, %u, %u, %u]",
                       (unsigned long long)plan.entries[i].start,
                       (unsigned long long)plan.entries[i].end,
                       (unsigned)plan.entries[i].source,
                       (unsigned)plan.entries[i].base_index,
                       (unsigned)plan.entries[i].sub_index);
            }
            printf("]");
        }
    }
    printf("\n}\n");
    free(dtb);
    return 0;
}

static int cmd_patch_adt(const char *dtb_path, const char *adt_in_path, const char *adt_out_path)
{
    size_t dtb_len = 0, adt_len = 0;
    uint8_t *dtb = read_file(dtb_path, &dtb_len);
    uint8_t *adt_raw = read_file(adt_in_path, &adt_len);
    if (!dtb || !adt_raw) { free(dtb); free(adt_raw); return 2; }

    struct em_memory_layout layout;
    assert(em_parse_fdt(dtb, dtb_len, kErhaiBoardReserved, ERHAI_BOARD_RESERVED_COUNT, &layout) == 1);

    size_t cap = adt_len + DARWIN_ADT_EXTRA_BYTES;
    uint8_t *tree = calloc(1U, cap);
    assert(tree != NULL);
    memcpy(tree, adt_raw, adt_len);
    UINTN tlen = adt_len;

    struct em_run banks_runs[EM_MAX_BANKS];
    struct em_run excl_runs[EM_MAX_EXCLUDED];
    struct em_run outside_runs[EM_MAX_OUTSIDE];
    memset(outside_runs, 0, sizeof(outside_runs));
    for (em_u32 i = 0; i < layout.bank_count; ++i) {
        banks_runs[i].base = layout.banks[i].start;
        banks_runs[i].size = layout.banks[i].end - layout.banks[i].start;
    }
    for (em_u32 i = 0; i < layout.excluded_count; ++i) {
        excl_runs[i].base = layout.excluded[i].start;
        excl_runs[i].size = layout.excluded[i].end - layout.excluded[i].start;
    }
    for (em_u32 i = 0; i < layout.outside_count; ++i) {
        outside_runs[i].base = layout.outside[i].start;
        outside_runs[i].size = layout.outside[i].end - layout.outside[i].start;
    }

    assert(darwin_adt_set_chosen_property(tree, &tlen, cap, "dram-base",
                                          (const UINT8 *)&layout.dram_base, sizeof(layout.dram_base)));
    assert(darwin_adt_set_chosen_property(tree, &tlen, cap, "dram-size",
                                          (const UINT8 *)&layout.dram_size, sizeof(layout.dram_size)));
    assert(darwin_adt_set_chosen_property(tree, &tlen, cap, "darwinboot-dram-banks",
                                          (const UINT8 *)banks_runs, layout.bank_count * sizeof(struct em_run)));
    assert(darwin_adt_set_chosen_property(tree, &tlen, cap, "darwinboot-memory-size",
                                          (const UINT8 *)&layout.main_span, sizeof(layout.main_span)));
    assert(darwin_adt_set_chosen_property(tree, &tlen, cap, "darwinboot-memory-excluded",
                                          (const UINT8 *)excl_runs, layout.excluded_count * sizeof(struct em_run)));
    assert(darwin_adt_set_chosen_property(tree, &tlen, cap, "darwinboot-memory-outside",
                                          (const UINT8 *)outside_runs, sizeof(outside_runs)));

    // Verify overflow refusal leaves buffer untouched.
    uint8_t *snap = malloc(tlen);
    assert(snap != NULL);
    memcpy(snap, tree, tlen);
    UINTN snap_len = tlen;
    assert(!darwin_adt_set_chosen_property(tree, &tlen, tlen + 16U, "too-big-prop",
                                           (const UINT8 *)outside_runs, sizeof(outside_runs)));
    assert(tlen == snap_len && memcmp(tree, snap, tlen) == 0);
    free(snap);

    // Verify em_subtract_single edge cases.
    struct em_range covered[3] = {{0x1000, 0x3000}, {0x5000, 0x7000}, {0x2000, 0x4000}};
    struct em_range gaps[8];
    em_u32 g = em_subtract_single(0x0, 0x8000, covered, 3U, gaps, 8U);
    assert(g == 3U);
    assert(gaps[0].start == 0x0 && gaps[0].end == 0x1000);
    assert(gaps[1].start == 0x4000 && gaps[1].end == 0x5000);
    assert(gaps[2].start == 0x7000 && gaps[2].end == 0x8000);
    assert(em_subtract_single(0x1000, 0x4000, covered, 3U, gaps, 8U) == 0U);
    assert(em_subtract_single(0x0, 0x8000, covered, 3U, gaps, 2U) == ~0U);

    FILE *out = fopen(adt_out_path, "wb");
    assert(out != NULL);
    assert(fwrite(tree, 1U, tlen, out) == tlen);
    fclose(out);
    free(tree);
    free(dtb);
    free(adt_raw);
    return 0;
}

static int cmd_find_i2c(const char *dtb_path, const char *compatible)
{
    size_t dtb_len = 0;
    uint8_t *dtb = read_file(dtb_path, &dtb_len);
    if (!dtb) {
        fprintf(stderr, "cannot read %s\n", dtb_path);
        return 2;
    }
    em_u32 address = 0;
    if (em_find_i2c_device(dtb, dtb_len, compatible, &address)) printf("%u\n", address);
    else printf("none\n");
    free(dtb);
    return 0;
}

static int cmd_find_gunyah(const char *dtb_path)
{
    size_t dtb_len = 0;
    uint8_t *dtb = read_file(dtb_path, &dtb_len);
    if (!dtb) {
        fprintf(stderr, "cannot read %s\n", dtb_path);
        return 2;
    }
    em_u8 queues[EM_GUNYAH_RM_BYTES];
    if (em_find_gunyah_rm(dtb, dtb_len, queues)) {
        for (unsigned i = 0; i < sizeof(queues); ++i) printf("%02x", queues[i]);
        printf("\n");
    } else {
        printf("none\n");
    }
    free(dtb);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "parse") == 0) {
        return cmd_parse(argv[2], argc >= 4 ? argv[3] : NULL);
    }
    if (argc == 5 && strcmp(argv[1], "patch-adt") == 0) {
        return cmd_patch_adt(argv[2], argv[3], argv[4]);
    }
    if (argc == 4 && strcmp(argv[1], "find-i2c") == 0) {
        return cmd_find_i2c(argv[2], argv[3]);
    }
    if (argc == 3 && strcmp(argv[1], "find-gunyah") == 0) {
        return cmd_find_gunyah(argv[2]);
    }
    fprintf(stderr, "usage: %s parse DTB [BASE_TXT] | patch-adt DTB ADT_IN ADT_OUT | find-i2c DTB COMPATIBLE | find-gunyah DTB\n", argv[0]);
    return 2;
}
