/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host check of one split Qualcomm image (NAME.mdt and NAME.bNN) with the same parser the ADSP loader uses.
 * Usage: cdsp-mdt-check DIRECTORY STEM REGION_BASE REGION_SIZE
 * Prints one line and exits 0 only when every loadable segment fits the region. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "QcomMdt.h"

static unsigned char *pieces[QCOM_MDT_MAX_SEGMENTS];
static long sizes[QCOM_MDT_MAX_SEGMENTS];

static long slurp(const char *path, unsigned char **out)
{
    FILE *file = fopen(path, "rb");
    long size;
    if (!file) {
        *out = NULL;
        return -1;
    }
    if (fseek(file, 0, SEEK_END) || (size = ftell(file)) < 0 || fseek(file, 0, SEEK_SET)) {
        fclose(file);
        return -1;
    }
    *out = malloc(size ? (size_t)size : 1);
    if (!*out || fread(*out, 1, (size_t)size, file) != (size_t)size) {
        fclose(file);
        return -1;
    }
    fclose(file);
    return size;
}

static int piece_read(void *context, unsigned piece, uint64_t offset, void *to, size_t length)
{
    (void)context;
    if (piece >= QCOM_MDT_MAX_SEGMENTS || !pieces[piece] || offset + length > (uint64_t)sizes[piece])
        return -1;
    memcpy(to, pieces[piece] + offset, length);
    return 0;
}

static int joined_read(void *context, uint64_t offset, void *to, size_t length)
{
    return qcom_mdt_split_read(context, piece_read, NULL, offset, to, length) ? -1 : 0;
}

int main(int argc, char **argv)
{
    char path[1024];
    QcomMdtSplit split;
    QcomMdtImage image;
    uint64_t base, region, span;
    unsigned loads = 0;
    int rc;

    if (argc != 5) {
        fprintf(stderr, "usage: %s DIRECTORY STEM REGION_BASE REGION_SIZE\n", argv[0]);
        return 2;
    }
    base = strtoull(argv[3], NULL, 0);
    region = strtoull(argv[4], NULL, 0);
    snprintf(path, sizeof path, "%s/%s.mdt", argv[1], argv[2]);
    sizes[0] = slurp(path, &pieces[0]);
    if (sizes[0] < 0) {
        printf("FAIL %s: missing %s.mdt\n", argv[2], argv[2]);
        return 1;
    }
    rc = qcom_mdt_split(&split, pieces[0], (size_t)sizes[0]);
    if (rc) {
        printf("FAIL %s: split headers rc=%d\n", argv[2], rc);
        return 1;
    }
    for (unsigned i = 1; i < split.count; i++) {
        if (!split.piece[i].size)
            continue;
        snprintf(path, sizeof path, "%s/%s.b%02u", argv[1], argv[2], i);
        sizes[i] = slurp(path, &pieces[i]);
        if (sizes[i] < 0) {
            printf("FAIL %s: missing %s.b%02u\n", argv[2], argv[2], i);
            return 1;
        }
        if ((uint64_t)sizes[i] < split.piece[i].size) {
            printf("FAIL %s: %s.b%02u is shorter than its segment\n", argv[2], argv[2], i);
            return 1;
        }
    }
    rc = qcom_mdt_parse(&image, split.size, joined_read, &split);
    if (rc) {
        printf("FAIL %s: parse rc=%d\n", argv[2], rc);
        return 1;
    }
    for (unsigned i = 0; i < image.count; i++) {
        uint64_t offset = 0;
        if (!image.segment[i].load)
            continue;
        if (qcom_mdt_place(&image, i, base, region, &offset)) {
            printf("FAIL %s: segment %u does not fit the region\n", argv[2], i);
            return 1;
        }
        loads++;
    }
    span = qcom_mdt_span(&image);
    if (span > region) {
        printf("FAIL %s: span %#llx exceeds region %#llx\n", argv[2],
               (unsigned long long)span, (unsigned long long)region);
        return 1;
    }
    printf("OK %s: segments=%u loads=%u relocatable=%u span=%#llx region=%#llx\n",
           argv[2], image.count, loads, image.relocatable,
           (unsigned long long)span, (unsigned long long)region);
    return 0;
}
