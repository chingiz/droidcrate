// droidcrate's gralloc wrapper for redroid, installed as /odm/lib64/hw/gralloc.redroid.so.
//
// libhardware looks in /odm/lib64/hw before /vendor/lib64/hw, so this module loads in
// place of redroid's own gralloc and forwards to it. What it adds:
//   - YCbCr_420_888 and NV21 buffers: allocated as RGBA big enough for an NV21 layout,
//     with the layout written at the end of the buffer (dc_layout.h), and lock_ycbcr
//   - BLOB buffers (JPEG): allocated as RGBA of at least the asked-for bytes
//   - IMPLEMENTATION_DEFINED: allocated as RGBA_8888
// Everything else, and every buffer that isn't one of these, goes to redroid's module.
//
// The structs below mirror AOSP's hardware/hardware.h and hardware/gralloc.h (LP64).

#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dc_layout.h"

#define TAG "dc_gralloc"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

#define BASE_MODULE "/vendor/lib64/hw/gralloc.redroid.so"

#define MAKE_TAG(A, B, C, D) (((A) << 24) | ((B) << 16) | ((C) << 8) | (D))
#define HARDWARE_MODULE_TAG MAKE_TAG('H', 'W', 'M', 'T')
#define HARDWARE_DEVICE_TAG MAKE_TAG('H', 'W', 'D', 'T')
#define GRALLOC_MODULE_API_VERSION_0_2 2

enum {
    FMT_RGBA_8888 = 1,
    FMT_YCRCB_420_SP = 0x11, /* NV21 */
    FMT_BLOB = 0x21,
    FMT_IMPLEMENTATION_DEFINED = 0x22,
    FMT_YCBCR_420_888 = 0x23,
};

typedef const struct native_handle* buffer_handle_t;
struct native_handle {
    int version;
    int numFds;
    int numInts;
    int data[0];
};

struct hw_module_t;
struct hw_device_t;
struct hw_module_methods_t {
    int (*open)(const struct hw_module_t* module, const char* id, struct hw_device_t** device);
};
struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char* id;
    const char* name;
    const char* author;
    struct hw_module_methods_t* methods;
    void* dso;
    uint64_t reserved[32 - 7];
};
struct hw_device_t {
    uint32_t tag;
    uint32_t version;
    struct hw_module_t* module;
    uint64_t reserved[12];
    int (*close)(struct hw_device_t* device);
};
_Static_assert(sizeof(struct hw_module_t) == 248, "hw_module_t layout");
_Static_assert(sizeof(struct hw_device_t) == 120, "hw_device_t layout");

struct android_ycbcr {
    void* y;
    void* cb;
    void* cr;
    size_t ystride;
    size_t cstride;
    size_t chroma_step;
    uint32_t reserved[8];
};

struct gralloc_module_t {
    struct hw_module_t common;
    int (*registerBuffer)(const struct gralloc_module_t*, buffer_handle_t);
    int (*unregisterBuffer)(const struct gralloc_module_t*, buffer_handle_t);
    int (*lock)(const struct gralloc_module_t*, buffer_handle_t, int usage, int l, int t, int w, int h,
                void** vaddr);
    int (*unlock)(const struct gralloc_module_t*, buffer_handle_t);
    int (*perform)(const struct gralloc_module_t*, int operation, ...);
    int (*lock_ycbcr)(const struct gralloc_module_t*, buffer_handle_t, int usage, int l, int t, int w,
                      int h, struct android_ycbcr* ycbcr);
    int (*lockAsync)(const struct gralloc_module_t*, buffer_handle_t, int usage, int l, int t, int w,
                     int h, void** vaddr, int fenceFd);
    int (*unlockAsync)(const struct gralloc_module_t*, buffer_handle_t, int* fenceFd);
    int (*lockAsync_ycbcr)(const struct gralloc_module_t*, buffer_handle_t, int usage, int l, int t,
                           int w, int h, struct android_ycbcr* ycbcr, int fenceFd);
    int32_t (*getTransportSize)(const struct gralloc_module_t*, buffer_handle_t, uint32_t* outNumFds,
                                uint32_t* outNumInts);
    int32_t (*validateBufferSize)(const struct gralloc_module_t*, buffer_handle_t, uint32_t w,
                                  uint32_t h, int32_t format, int usage, uint32_t stride);
    void* reserved_proc[1];
};

struct alloc_device_t {
    struct hw_device_t common;
    int (*alloc)(struct alloc_device_t* dev, int w, int h, int format, int usage,
                 buffer_handle_t* handle, int* stride);
    int (*free)(struct alloc_device_t* dev, buffer_handle_t handle);
    void (*dump)(struct alloc_device_t* dev, char* buff, int buff_len);
    void* reserved_proc[7];
};

/* redroid's private_handle_t (1 fd, 8 ints) */
struct redroid_handle {
    struct native_handle header;
    int fd;
    int magic;
    int flags;
    int size;
    int offset;
    uint64_t base;
    int pid;
};
_Static_assert(offsetof(struct redroid_handle, base) == 32, "private_handle_t layout");

/* Our module: gralloc_module_t first, then zeroed room where redroid's private_module_t
 * keeps its framebuffer fields, in case anything casts the module to that type. */
struct dc_module {
    struct gralloc_module_t base;
    char private_room[1024];
};

struct dc_device {
    struct alloc_device_t device;
    struct alloc_device_t* base;
};

static const struct gralloc_module_t* g_base;

static const struct gralloc_module_t* base_module(void) {
    if (g_base) return g_base;
    void* dso = dlopen(BASE_MODULE, RTLD_NOW | RTLD_LOCAL);
    if (!dso) {
        LOGE("dlopen %s: %s", BASE_MODULE, dlerror());
        return NULL;
    }
    struct gralloc_module_t* hmi = (struct gralloc_module_t*)dlsym(dso, "HMI");
    if (!hmi) {
        LOGE("no HMI in %s", BASE_MODULE);
        return NULL;
    }
    hmi->common.dso = dso;
    g_base = hmi;
    return g_base;
}

static int is_redroid_handle(buffer_handle_t h) {
    const struct redroid_handle* r = (const struct redroid_handle*)h;
    return h && h->numFds == 1 && h->numInts == DC_REDROID_HANDLE_INTS &&
           r->magic == DC_REDROID_HANDLE_MAGIC;
}

static struct dc_layout* layout_of(buffer_handle_t h, void* vaddr) {
    const struct redroid_handle* r = (const struct redroid_handle*)h;
    if (!vaddr || r->size < (int)sizeof(struct dc_layout)) return NULL;
    struct dc_layout* layout = (struct dc_layout*)((char*)vaddr + r->size - sizeof(struct dc_layout));
    return layout->magic == DC_LAYOUT_MAGIC ? layout : NULL;
}

/* ---- module functions: forward, plus lock_ycbcr ---- */

static int dc_register(const struct gralloc_module_t* m, buffer_handle_t h) {
    const struct gralloc_module_t* b = base_module();
    return b ? b->registerBuffer(b, h) : -ENODEV;
}

static int dc_unregister(const struct gralloc_module_t* m, buffer_handle_t h) {
    const struct gralloc_module_t* b = base_module();
    return b ? b->unregisterBuffer(b, h) : -ENODEV;
}

static int dc_lock(const struct gralloc_module_t* m, buffer_handle_t h, int usage, int l, int t, int w,
                   int hh, void** vaddr) {
    const struct gralloc_module_t* b = base_module();
    return b ? b->lock(b, h, usage, l, t, w, hh, vaddr) : -ENODEV;
}

static int dc_unlock(const struct gralloc_module_t* m, buffer_handle_t h) {
    const struct gralloc_module_t* b = base_module();
    return b ? b->unlock(b, h) : -ENODEV;
}

static int dc_lock_ycbcr(const struct gralloc_module_t* m, buffer_handle_t h, int usage, int l, int t,
                         int w, int hh, struct android_ycbcr* ycbcr) {
    const struct gralloc_module_t* b = base_module();
    if (!b || !ycbcr || !is_redroid_handle(h)) return -EINVAL;
    void* vaddr = NULL;
    int err = b->lock(b, h, usage, l, t, w, hh, &vaddr);
    if (err) return err;
    const struct dc_layout* layout = layout_of(h, vaddr);
    if (!layout) {
        b->unlock(b, h);
        return -EINVAL; /* not a YUV buffer we allocated */
    }
    char* base = (char*)vaddr;
    memset(ycbcr, 0, sizeof(*ycbcr));
    ycbcr->y = base;
    ycbcr->cr = base + layout->chroma_offset;
    ycbcr->cb = base + layout->chroma_offset + 1;
    ycbcr->ystride = layout->ystride;
    ycbcr->cstride = layout->cstride;
    ycbcr->chroma_step = layout->chroma_step;
    return 0;
}

/* ---- allocator device ---- */

static int dc_alloc(struct alloc_device_t* dev, int w, int h, int format, int usage,
                    buffer_handle_t* handle, int* stride) {
    struct dc_device* d = (struct dc_device*)dev;
    struct alloc_device_t* b = d->base;
    if (w <= 0 || h <= 0) return b->alloc(b, w, h, format, usage, handle, stride);

    if (format == FMT_IMPLEMENTATION_DEFINED) {
        return b->alloc(b, w, h, FMT_RGBA_8888, usage, handle, stride);
    }

    if (format == FMT_BLOB) {
        /* w*h bytes (JPEG buffers come as size x 1), as 4096-byte RGBA rows */
        const size_t bytes = (size_t)w * (size_t)h;
        const int rows = (int)((bytes + 4095) / 4096);
        int ignored = 0;
        int err = b->alloc(b, 1024, rows, FMT_RGBA_8888, usage, handle, &ignored);
        if (!err) *stride = w;
        return err;
    }

    if (format == FMT_YCBCR_420_888 || format == FMT_YCRCB_420_SP) {
        /* NV21: Y plane, then interleaved V/U at half height; layout note at the end */
        const uint32_t ystride = ((uint32_t)w + 15u) & ~15u;
        const uint32_t crows = ((uint32_t)h + 1u) / 2u;
        const size_t bytes = (size_t)ystride * h + (size_t)ystride * crows + sizeof(struct dc_layout);
        const int rows = (int)((bytes + ystride - 1) / ystride);
        int ignored = 0;
        int err = b->alloc(b, (int)(ystride / 4), rows, FMT_RGBA_8888, usage, handle, &ignored);
        if (err) return err;
        const struct gralloc_module_t* bm = base_module();
        void* vaddr = NULL;
        if (bm && bm->lock(bm, *handle, 0, 0, 0, (int)(ystride / 4), rows, &vaddr) == 0 && vaddr) {
            const struct redroid_handle* r = (const struct redroid_handle*)*handle;
            struct dc_layout* layout =
                    (struct dc_layout*)((char*)vaddr + r->size - sizeof(struct dc_layout));
            memset(layout, 0, sizeof(*layout));
            layout->magic = DC_LAYOUT_MAGIC;
            layout->format = (uint32_t)format;
            layout->width = (uint32_t)w;
            layout->height = (uint32_t)h;
            layout->ystride = ystride;
            layout->cstride = ystride;
            layout->chroma_offset = ystride * (uint32_t)h;
            layout->chroma_step = 2;
            /* start black: Y 16, V/U 128 */
            memset(vaddr, 16, (size_t)ystride * h);
            memset((char*)vaddr + layout->chroma_offset, 128, (size_t)ystride * crows);
            bm->unlock(bm, *handle);
        } else {
            LOGE("could not map a new %dx%d YUV buffer", w, h);
            b->free(b, *handle);
            *handle = NULL;
            return -ENOMEM;
        }
        *stride = (int)ystride;
        return 0;
    }

    return b->alloc(b, w, h, format, usage, handle, stride);
}

static int dc_free(struct alloc_device_t* dev, buffer_handle_t handle) {
    struct dc_device* d = (struct dc_device*)dev;
    return d->base->free(d->base, handle);
}

static int dc_close(struct hw_device_t* dev) {
    struct dc_device* d = (struct dc_device*)dev;
    if (d->base && d->base->common.close) d->base->common.close(&d->base->common);
    free(d);
    return 0;
}

static int dc_open(const struct hw_module_t* module, const char* name, struct hw_device_t** device) {
    const struct gralloc_module_t* b = base_module();
    if (!b) return -ENODEV;
    struct hw_device_t* base_dev = NULL;
    int err = b->common.methods->open(&b->common, name, &base_dev);
    if (err || !base_dev) return err ? err : -ENODEV;
    if (strcmp(name, "gpu0") != 0) {
        *device = base_dev; /* framebuffer device: redroid's as is */
        return 0;
    }
    struct dc_device* d = (struct dc_device*)calloc(1, sizeof(*d));
    if (!d) {
        base_dev->close(base_dev);
        return -ENOMEM;
    }
    d->base = (struct alloc_device_t*)base_dev;
    d->device.common.tag = HARDWARE_DEVICE_TAG;
    d->device.common.version = 0;
    d->device.common.module = (struct hw_module_t*)module;
    d->device.common.close = dc_close;
    d->device.alloc = dc_alloc;
    d->device.free = dc_free;
    *device = &d->device.common;
    return 0;
}

static struct hw_module_methods_t dc_methods = {.open = dc_open};

__attribute__((visibility("default"))) struct dc_module HMI = {
        .base =
                {
                        .common =
                                {
                                        .tag = HARDWARE_MODULE_TAG,
                                        .module_api_version = GRALLOC_MODULE_API_VERSION_0_2,
                                        .hal_api_version = 0,
                                        .id = "gralloc",
                                        .name = "droidcrate gralloc (YUV, BLOB) over redroid",
                                        .author = "droidcrate",
                                        .methods = &dc_methods,
                                },
                        .registerBuffer = dc_register,
                        .unregisterBuffer = dc_unregister,
                        .lock = dc_lock,
                        .unlock = dc_unlock,
                        .lock_ycbcr = dc_lock_ycbcr,
                },
};
