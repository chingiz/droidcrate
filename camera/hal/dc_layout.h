// Shared between droidcrate's gralloc wrapper (dc_gralloc.c) and camera HAL
// (droidcrate_camera.cpp).
//
// redroid's gralloc (the old ashmem "default" gralloc) can't allocate YUV or BLOB
// buffers. The wrapper allocates them as larger RGBA buffers instead and writes this
// note in the last 64 bytes of the shared memory, so every process that maps the
// buffer can find the planes.
//
// The buffer handle is redroid's private_handle_t: 1 fd, then 8 ints
// (magic, flags, size, offset, base lo/hi, pid, padding). size is the mapped length.
#pragma once
#include <stdint.h>

#define DC_LAYOUT_MAGIC 0x31594344u /* "DCY1" */
#define DC_REDROID_HANDLE_MAGIC 0x3141592
#define DC_REDROID_HANDLE_INTS 8
#define DC_HANDLE_INT_SIZE 2 /* index of `size` among the ints */

struct dc_layout {
    uint32_t magic;
    uint32_t format;        /* the HAL pixel format that was asked for */
    uint32_t width;
    uint32_t height;
    uint32_t ystride;       /* bytes per Y row */
    uint32_t cstride;       /* bytes per chroma row */
    uint32_t chroma_offset; /* first chroma byte: V, then U (NV21) */
    uint32_t chroma_step;   /* 2: V and U interleaved */
    uint32_t reserved[8];
};

#ifdef __cplusplus
static_assert(sizeof(struct dc_layout) == 64, "dc_layout is 64 bytes");
#else
_Static_assert(sizeof(struct dc_layout) == 64, "dc_layout is 64 bytes");
#endif
