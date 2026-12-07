#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vibe_pod_image_ops vibe_pod_image_ops_t;

/* Native-endian RGB565; capacity is the allocation available from pixels.
 * width/height are 1..65535, stride_pixels >= width. Output allocation ranges
 * must not overlap input allocation ranges. Read-only inputs may alias. */
typedef struct {
    uint16_t *pixels;
    uint32_t width, height;
    size_t stride_pixels, capacity_bytes;
} vibe_pod_image_surface_t;

typedef enum {
    VIBE_POD_IMAGE_NEAREST = 0,
    VIBE_POD_IMAGE_BILINEAR,
} vibe_pod_image_filter_t;

typedef enum {
    VIBE_POD_IMAGE_CW_0 = 0,
    VIBE_POD_IMAGE_CW_90 = 90,
    VIBE_POD_IMAGE_CW_180 = 180,
    VIBE_POD_IMAGE_CW_270 = 270,
} vibe_pod_image_rotation_t;

typedef enum {
    VIBE_POD_IMAGE_AUTO = 0, /* Conservative CPU until device thresholds exist. */
    VIBE_POD_IMAGE_CPU,
    VIBE_POD_IMAGE_PPA,      /* Prefer eligible PPA, otherwise complete CPU fallback. */
} vibe_pod_image_policy_t;

typedef enum {
    VIBE_POD_IMAGE_EXACT = 0,
    /* Caller explicitly accepts at most one quantization level in each
     * R5/G6/B5 channel. This is not one RGB888 level. */
    VIBE_POD_IMAGE_MAX_CHANNEL_ERROR_1,
} vibe_pod_image_accuracy_t;

typedef struct {
    vibe_pod_image_filter_t filter;
    vibe_pod_image_rotation_t rotation;
    vibe_pod_image_policy_t policy;
} vibe_pod_image_transform_t;

typedef enum {
    VIBE_POD_IMAGE_BACKEND_NONE = 0,
    VIBE_POD_IMAGE_BACKEND_CPU,
    VIBE_POD_IMAGE_BACKEND_PPA,
} vibe_pod_image_backend_t;

typedef struct {
    uint64_t cpu_operations, ppa_operations;
    uint64_t ppa_attempts;  /* Actual ppa_do_* calls, not registration attempts. */
    uint64_t ppa_fallbacks; /* Explicit PPA requests completed by CPU. */
    vibe_pod_image_backend_t last_backend;
    esp_err_t last_ppa_error;
} vibe_pod_image_stats_t;

/* Single-task owner; operations are synchronous. No per-operation allocation.
 * A lazy PPA client is registered only when an eligible request needs it.
 * On destroy failure retain the object and retry; no object is freed early. */
esp_err_t vibe_pod_image_ops_create(vibe_pod_image_ops_t **out);
esp_err_t vibe_pod_image_ops_destroy(vibe_pod_image_ops_t *ops);
esp_err_t vibe_pod_image_ops_get_stats(const vibe_pod_image_ops_t *ops,
                                     vibe_pod_image_stats_t *out);

/* Destination dimensions determine the exact final size. Scale before rotating
 * clockwise. NEAREST uses floor(index*source_size/scaled_size). BILINEAR uses
 * half-pixel centers clamped to the edge, Q16 coordinates, and rounds each
 * RGB565 channel to nearest. Neither operation swaps bytes for the panel.
 *
 * The original entry point is an EXACT wrapper. PPA supports exact unscaled
 * 90/180/270 rotations; transform_ex additionally permits HALF_PIXEL 2x
 * bilinear with explicit MAX_CHANNEL_ERROR_1. This candidate matched raw
 * hardware tests; AUTO remains CPU pending panel-inclusive measurements.
 * 1.25x stays CPU: raw Q8 reference is not the canonical Q16 reference here.
 * Other scaling (including exact-size 480->460) also falls back to CPU.
 * Output address/capacity must be 128-byte aligned for PPA; unaligned valid
 * surfaces still work through CPU. Partial PPA errors recompute all pixels.
 * A same-size, zero-rotation present should bypass this helper at the caller. */
esp_err_t vibe_pod_image_transform(vibe_pod_image_ops_t *ops,
                                  const vibe_pod_image_surface_t *source,
                                  vibe_pod_image_surface_t *destination,
                                  const vibe_pod_image_transform_t *transform);
esp_err_t vibe_pod_image_transform_ex(vibe_pod_image_ops_t *ops,
                                     const vibe_pod_image_surface_t *source,
                                     vibe_pod_image_surface_t *destination,
                                     const vibe_pod_image_transform_t *transform,
                                     vibe_pod_image_accuracy_t accuracy);

/* Equal-sized opaque background + foreground. Each 5/6/5 channel is
 * (fg*alpha + bg*(255-alpha) + 127)/255; alpha=0/255 is exact.
 * The original entry point is an EXACT wrapper: all EXACT blends use CPU.
 * Native-surface exhaustive channel-pair tests found alpha128 PPA differs by
 * one channel level from /255 rounded reference. Only explicit
 * MAX_CHANNEL_ERROR_1 permits PPA for alpha96 or alpha128. Other alphas use
 * CPU; 0/255 are CPU copies. AUTO stays CPU. Unsupported PPA records fallback
 * without a driver attempt; stats distinguish that from actual hardware. */
esp_err_t vibe_pod_image_blend(vibe_pod_image_ops_t *ops,
                              const vibe_pod_image_surface_t *background,
                              const vibe_pod_image_surface_t *foreground,
                              vibe_pod_image_surface_t *destination,
                              uint8_t foreground_alpha,
                              vibe_pod_image_policy_t policy);
esp_err_t vibe_pod_image_blend_ex(vibe_pod_image_ops_t *ops,
                                 const vibe_pod_image_surface_t *background,
                                 const vibe_pod_image_surface_t *foreground,
                                 vibe_pod_image_surface_t *destination,
                                 uint8_t foreground_alpha,
                                 vibe_pod_image_policy_t policy,
                                 vibe_pod_image_accuracy_t accuracy);

#ifdef __cplusplus
}
#endif
