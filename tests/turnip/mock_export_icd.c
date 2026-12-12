/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ICD for the CLI test. fixture.h supplies the bytes and injected VkResults. */
#include "fixture.h"
#include <assert.h>
#include <stdint.h>
#include <string.h>

static int instance, gpu, device, device_live;

static int create_instance(const uint32_t *info, void *allocator, void **out)
{
    assert(info[0] == 1 && !allocator);
    *out = &instance;
    return 0;
}

static int enumerate_gpu(void *handle, uint32_t *count, void **out)
{
    assert(handle == &instance && *count == 1);
    *out = &gpu;
    return 0;
}

static int create_device(void *physical, const uint32_t *info, void *allocator, void **out)
{
    assert(physical == &gpu && info[0] == 3 && !allocator);
    device_live = 1;
    *out = &device;
    return 0;
}

static void destroy_device(void *handle, void *allocator)
{
    assert(handle == &device && device_live && !allocator);
    device_live = 0;
}

static void destroy_instance(void *handle, void *allocator)
{
    assert(handle == &instance && !device_live && !allocator);
}

typedef void (*Proc)(void);
Proc vk_icdGetInstanceProcAddr(void *handle, const char *name)
{
    if (!handle && !strcmp(name, "vkCreateInstance")) return (Proc)create_instance;
    assert(handle == &instance);
    if (!strcmp(name, "vkDestroyInstance")) return (Proc)destroy_instance;
    if (!strcmp(name, "vkEnumeratePhysicalDevices")) return (Proc)enumerate_gpu;
    if (!strcmp(name, "vkCreateDevice")) return (Proc)create_device;
    if (!strcmp(name, "vkDestroyDevice")) return (Proc)destroy_device;
    return NULL;
}

int tu_export_builtin_shader_pack(void *handle, size_t *size, void *data)
{
    assert(device_live && handle == &device);
    if (!data) {
        *size = sizeof(pack);
        return 0;
    }
    assert(*size == sizeof(pack));
    memcpy(data, pack, sizeof(pack));
    return EXPORT_RESULT;
}

int tu_validate_builtin_shader_pack(void *handle, size_t size, const void *data)
{
    assert(device_live && handle == &device && size == sizeof(pack));
    assert(!memcmp(data, pack, size));
    return VALIDATE_RESULT;
}
