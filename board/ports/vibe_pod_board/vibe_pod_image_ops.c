#include "vibe_pod_image_ops.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "driver/ppa.h"
#endif

struct vibe_pod_image_ops {
    vibe_pod_image_stats_t stats;
#ifdef ESP_PLATFORM
    ppa_client_handle_t srm, blend;
#endif
};

static bool valid_policy(vibe_pod_image_policy_t policy)
{
    return policy == VIBE_POD_IMAGE_AUTO || policy == VIBE_POD_IMAGE_CPU || policy == VIBE_POD_IMAGE_PPA;
}

static bool valid_accuracy(vibe_pod_image_accuracy_t accuracy)
{
    return accuracy == VIBE_POD_IMAGE_EXACT || accuracy == VIBE_POD_IMAGE_MAX_CHANNEL_ERROR_1;
}

static bool valid_surface(const vibe_pod_image_surface_t *surface)
{
    if (!surface || !surface->pixels || !surface->width || !surface->height ||
        surface->width > UINT16_MAX || surface->height > UINT16_MAX ||
        (uintptr_t)surface->pixels % sizeof(uint16_t) ||
        surface->stride_pixels < surface->width || surface->stride_pixels > SIZE_MAX / sizeof(uint16_t)) return false;
    const size_t row = surface->stride_pixels * sizeof(uint16_t);
    const size_t last = (size_t)surface->width * sizeof(uint16_t);
    if ((size_t)(surface->height - 1) > (SIZE_MAX - last) / row) return false;
    const size_t required = (size_t)(surface->height - 1) * row + last;
    return required <= surface->capacity_bytes &&
        surface->capacity_bytes <= UINTPTR_MAX - (uintptr_t)surface->pixels;
}

static bool overlap(const vibe_pod_image_surface_t *a, const vibe_pod_image_surface_t *b)
{
    const uintptr_t left = (uintptr_t)a->pixels, right = (uintptr_t)b->pixels;
    return left < right + b->capacity_bytes && right < left + a->capacity_bytes;
}

esp_err_t vibe_pod_image_ops_create(vibe_pod_image_ops_t **out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    *out = calloc(1, sizeof(**out));
    return *out ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t vibe_pod_image_ops_destroy(vibe_pod_image_ops_t *ops)
{
    if (!ops) return ESP_ERR_INVALID_ARG;
#ifdef ESP_PLATFORM
    if (ops->blend) {
        const esp_err_t error = ppa_unregister_client(ops->blend);
        if (error != ESP_OK) return error;
        ops->blend = NULL;
    }
    if (ops->srm) {
        const esp_err_t error = ppa_unregister_client(ops->srm);
        if (error != ESP_OK) return error;
    }
#endif
    free(ops);
    return ESP_OK;
}

esp_err_t vibe_pod_image_ops_get_stats(const vibe_pod_image_ops_t *ops, vibe_pod_image_stats_t *out)
{
    if (!ops || !out) return ESP_ERR_INVALID_ARG;
    *out = ops->stats;
    return ESP_OK;
}

static void cpu_complete(vibe_pod_image_ops_t *ops, vibe_pod_image_policy_t policy, esp_err_t error)
{
    ++ops->stats.cpu_operations;
    if (policy == VIBE_POD_IMAGE_PPA) ++ops->stats.ppa_fallbacks;
    ops->stats.last_backend = VIBE_POD_IMAGE_BACKEND_CPU;
    ops->stats.last_ppa_error = policy == VIBE_POD_IMAGE_PPA ? error : ESP_OK;
}

static uint32_t sample_coordinate(uint32_t index, uint32_t source, uint32_t scaled)
{
    /* At the documented dimension limit every intermediate fits uint64_t. */
    const int64_t center = (int64_t)(((uint64_t)(2 * index + 1) * source << 15) / scaled) - 32768;
    if (center <= 0) return 0;
    const uint32_t maximum = (source - 1) << 16;
    return (uint64_t)center < maximum ? (uint32_t)center : maximum;
}

static unsigned bilinear_channel(unsigned a, unsigned b, unsigned c, unsigned d,
                                  uint32_t fx, uint32_t fy)
{
    const uint64_t top = (uint64_t)a * (65536 - fx) + (uint64_t)b * fx;
    const uint64_t bottom = (uint64_t)c * (65536 - fx) + (uint64_t)d * fx;
    return (unsigned)((top * (65536 - fy) + bottom * fy + (UINT64_C(1) << 31)) >> 32);
}

static uint16_t bilinear_pixel(const vibe_pod_image_surface_t *source,
                               uint32_t x, uint32_t y, uint32_t scaled_w, uint32_t scaled_h)
{
    const uint32_t qx = sample_coordinate(x, source->width, scaled_w);
    const uint32_t qy = sample_coordinate(y, source->height, scaled_h);
    const uint32_t x0 = qx >> 16, y0 = qy >> 16;
    const uint32_t x1 = x0 + 1 < source->width ? x0 + 1 : x0;
    const uint32_t y1 = y0 + 1 < source->height ? y0 + 1 : y0;
    const uint16_t a = source->pixels[(size_t)y0 * source->stride_pixels + x0];
    const uint16_t b = source->pixels[(size_t)y0 * source->stride_pixels + x1];
    const uint16_t c = source->pixels[(size_t)y1 * source->stride_pixels + x0];
    const uint16_t d = source->pixels[(size_t)y1 * source->stride_pixels + x1];
    const uint32_t fx = qx & 65535, fy = qy & 65535;
    return (uint16_t)((bilinear_channel(a >> 11, b >> 11, c >> 11, d >> 11, fx, fy) << 11) |
        (bilinear_channel((a >> 5) & 63, (b >> 5) & 63, (c >> 5) & 63, (d >> 5) & 63, fx, fy) << 5) |
        bilinear_channel(a & 31, b & 31, c & 31, d & 31, fx, fy));
}

static void transform_cpu(const vibe_pod_image_surface_t *source, vibe_pod_image_surface_t *out,
                           const vibe_pod_image_transform_t *transform, uint32_t scaled_w, uint32_t scaled_h)
{
    for (uint32_t y = 0; y < out->height; ++y) {
        uint16_t *row = out->pixels + (size_t)y * out->stride_pixels;
        for (uint32_t x = 0; x < out->width; ++x) {
            uint32_t u = x, v = y;
            switch (transform->rotation) {
            case VIBE_POD_IMAGE_CW_90: u = y; v = scaled_h - 1 - x; break;
            case VIBE_POD_IMAGE_CW_180: u = scaled_w - 1 - x; v = scaled_h - 1 - y; break;
            case VIBE_POD_IMAGE_CW_270: u = scaled_w - 1 - y; v = x; break;
            default: break;
            }
            if (transform->filter == VIBE_POD_IMAGE_BILINEAR) {
                row[x] = bilinear_pixel(source, u, v, scaled_w, scaled_h);
            } else {
                const size_t sx = (uint64_t)u * source->width / scaled_w;
                const size_t sy = (uint64_t)v * source->height / scaled_h;
                row[x] = source->pixels[sy * source->stride_pixels + sx];
            }
        }
    }
}

#ifdef ESP_PLATFORM
static bool ppa_picture_fits(const vibe_pod_image_surface_t *surface)
{
    return surface->stride_pixels <= 0x3fff && surface->height <= 0x3fff &&
        surface->stride_pixels <= SIZE_MAX / surface->height / sizeof(uint16_t) &&
        surface->stride_pixels * surface->height * sizeof(uint16_t) <= surface->capacity_bytes;
}

static bool ppa_output_fits(const vibe_pod_image_surface_t *surface)
{
    return ppa_picture_fits(surface) && (uintptr_t)surface->pixels % 128 == 0 &&
        surface->capacity_bytes % 128 == 0 && surface->capacity_bytes <= UINT32_MAX;
}
#endif

static esp_err_t transform_ppa(vibe_pod_image_ops_t *ops, const vibe_pod_image_surface_t *source,
                               vibe_pod_image_surface_t *out, const vibe_pod_image_transform_t *transform,
                               uint32_t scaled_w, uint32_t scaled_h, vibe_pod_image_accuracy_t accuracy)
{
#ifdef ESP_PLATFORM
    const bool unscaled = source->width == scaled_w && source->height == scaled_h;
    const bool twice = (uint64_t)source->width * 2 == scaled_w && (uint64_t)source->height * 2 == scaled_h;
    const bool measured_scale = twice && transform->filter == VIBE_POD_IMAGE_BILINEAR &&
        accuracy == VIBE_POD_IMAGE_MAX_CHANNEL_ERROR_1;
    if ((!unscaled && !measured_scale) || (unscaled && transform->rotation == VIBE_POD_IMAGE_CW_0) ||
        !ppa_picture_fits(source) || !ppa_output_fits(out)) return ESP_ERR_NOT_SUPPORTED;
    if (!ops->srm) {
        const ppa_client_config_t config = {.oper_type = PPA_OPERATION_SRM};
        const esp_err_t error = ppa_register_client(&config, &ops->srm);
        if (error != ESP_OK) return error;
    }
    ppa_srm_rotation_angle_t angle = PPA_SRM_ROTATION_ANGLE_0;
    if (transform->rotation == VIBE_POD_IMAGE_CW_90) angle = PPA_SRM_ROTATION_ANGLE_270;
    else if (transform->rotation == VIBE_POD_IMAGE_CW_180) angle = PPA_SRM_ROTATION_ANGLE_180;
    else if (transform->rotation == VIBE_POD_IMAGE_CW_270) angle = PPA_SRM_ROTATION_ANGLE_90;
    const ppa_srm_oper_config_t operation = {
        .in = {.buffer = source->pixels, .pic_w = source->stride_pixels, .pic_h = source->height,
               .block_w = source->width, .block_h = source->height, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = out->pixels, .buffer_size = out->capacity_bytes, .pic_w = out->stride_pixels,
                .pic_h = out->height, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .rotation_angle = angle, .scale_x = unscaled ? 1.0f : 2.0f,
        .scale_y = unscaled ? 1.0f : 2.0f, .mode = PPA_TRANS_MODE_BLOCKING,
    };
    ++ops->stats.ppa_attempts;
    return ppa_do_scale_rotate_mirror(ops->srm, &operation);
#else
    (void)ops; (void)source; (void)out; (void)transform; (void)scaled_w; (void)scaled_h; (void)accuracy;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t vibe_pod_image_transform(vibe_pod_image_ops_t *ops, const vibe_pod_image_surface_t *source,
                                  vibe_pod_image_surface_t *out, const vibe_pod_image_transform_t *transform)
{
    return vibe_pod_image_transform_ex(ops, source, out, transform, VIBE_POD_IMAGE_EXACT);
}

esp_err_t vibe_pod_image_transform_ex(vibe_pod_image_ops_t *ops, const vibe_pod_image_surface_t *source,
                                     vibe_pod_image_surface_t *out, const vibe_pod_image_transform_t *transform,
                                     vibe_pod_image_accuracy_t accuracy)
{
    if (!ops || !transform || !valid_surface(source) || !valid_surface(out) || overlap(source, out) ||
        !valid_policy(transform->policy) || !valid_accuracy(accuracy) ||
        (transform->filter != VIBE_POD_IMAGE_NEAREST && transform->filter != VIBE_POD_IMAGE_BILINEAR) ||
        (transform->rotation != VIBE_POD_IMAGE_CW_0 && transform->rotation != VIBE_POD_IMAGE_CW_90 &&
         transform->rotation != VIBE_POD_IMAGE_CW_180 && transform->rotation != VIBE_POD_IMAGE_CW_270)) return ESP_ERR_INVALID_ARG;
    const bool quarter_turn = transform->rotation == VIBE_POD_IMAGE_CW_90 || transform->rotation == VIBE_POD_IMAGE_CW_270;
    const uint32_t scaled_w = quarter_turn ? out->height : out->width;
    const uint32_t scaled_h = quarter_turn ? out->width : out->height;
    esp_err_t error = ESP_ERR_NOT_SUPPORTED;
    if (transform->policy == VIBE_POD_IMAGE_PPA) {
        error = transform_ppa(ops, source, out, transform, scaled_w, scaled_h, accuracy);
        if (error == ESP_OK) {
            ++ops->stats.ppa_operations;
            ops->stats.last_backend = VIBE_POD_IMAGE_BACKEND_PPA;
            ops->stats.last_ppa_error = ESP_OK;
            return ESP_OK;
        }
    }
    if (transform->rotation == VIBE_POD_IMAGE_CW_0 && source->width == out->width && source->height == out->height) {
        for (uint32_t y = 0; y < out->height; ++y)
            memcpy(out->pixels + (size_t)y * out->stride_pixels,
                   source->pixels + (size_t)y * source->stride_pixels, (size_t)out->width * sizeof(uint16_t));
    } else {
        transform_cpu(source, out, transform, scaled_w, scaled_h);
    }
    cpu_complete(ops, transform->policy, error);
    return ESP_OK;
}

static esp_err_t blend_ppa(vibe_pod_image_ops_t *ops, const vibe_pod_image_surface_t *background,
                           const vibe_pod_image_surface_t *foreground, vibe_pod_image_surface_t *out,
                           uint8_t alpha, vibe_pod_image_accuracy_t accuracy)
{
#ifdef ESP_PLATFORM
    if (accuracy != VIBE_POD_IMAGE_MAX_CHANNEL_ERROR_1 || (alpha != 96 && alpha != 128) ||
        !ppa_picture_fits(background) || !ppa_picture_fits(foreground) || !ppa_output_fits(out)) return ESP_ERR_NOT_SUPPORTED;
    if (!ops->blend) {
        const ppa_client_config_t config = {.oper_type = PPA_OPERATION_BLEND};
        const esp_err_t error = ppa_register_client(&config, &ops->blend);
        if (error != ESP_OK) return error;
    }
    const ppa_blend_oper_config_t operation = {
        .in_bg = {.buffer = background->pixels, .pic_w = background->stride_pixels, .pic_h = background->height,
                  .block_w = background->width, .block_h = background->height, .blend_cm = PPA_BLEND_COLOR_MODE_RGB565},
        .in_fg = {.buffer = foreground->pixels, .pic_w = foreground->stride_pixels, .pic_h = foreground->height,
                  .block_w = foreground->width, .block_h = foreground->height, .blend_cm = PPA_BLEND_COLOR_MODE_RGB565},
        .out = {.buffer = out->pixels, .buffer_size = out->capacity_bytes, .pic_w = out->stride_pixels,
                .pic_h = out->height, .blend_cm = PPA_BLEND_COLOR_MODE_RGB565},
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE, .bg_alpha_fix_val = 255,
        .fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE, .fg_alpha_fix_val = alpha, .mode = PPA_TRANS_MODE_BLOCKING,
    };
    ++ops->stats.ppa_attempts;
    return ppa_do_blend(ops->blend, &operation);
#else
    (void)ops; (void)background; (void)foreground; (void)out; (void)alpha; (void)accuracy;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t vibe_pod_image_blend(vibe_pod_image_ops_t *ops, const vibe_pod_image_surface_t *background,
                              const vibe_pod_image_surface_t *foreground, vibe_pod_image_surface_t *out,
                              uint8_t alpha, vibe_pod_image_policy_t policy)
{
    return vibe_pod_image_blend_ex(ops, background, foreground, out, alpha, policy, VIBE_POD_IMAGE_EXACT);
}

esp_err_t vibe_pod_image_blend_ex(vibe_pod_image_ops_t *ops, const vibe_pod_image_surface_t *background,
                                 const vibe_pod_image_surface_t *foreground, vibe_pod_image_surface_t *out,
                                 uint8_t alpha, vibe_pod_image_policy_t policy, vibe_pod_image_accuracy_t accuracy)
{
    if (!ops || !valid_surface(background) || !valid_surface(foreground) || !valid_surface(out) ||
        !valid_policy(policy) || !valid_accuracy(accuracy) || overlap(background, out) || overlap(foreground, out) ||
        background->width != foreground->width || background->height != foreground->height ||
        background->width != out->width || background->height != out->height) return ESP_ERR_INVALID_ARG;
    esp_err_t error = ESP_ERR_NOT_SUPPORTED;
    if (policy == VIBE_POD_IMAGE_PPA) {
        error = blend_ppa(ops, background, foreground, out, alpha, accuracy);
        if (error == ESP_OK) {
            ++ops->stats.ppa_operations;
            ops->stats.last_backend = VIBE_POD_IMAGE_BACKEND_PPA;
            ops->stats.last_ppa_error = ESP_OK;
            return ESP_OK;
        }
    }
    if (alpha == 0 || alpha == 255) {
        const vibe_pod_image_surface_t *source = alpha ? foreground : background;
        for (uint32_t y = 0; y < out->height; ++y)
            memcpy(out->pixels + (size_t)y * out->stride_pixels,
                   source->pixels + (size_t)y * source->stride_pixels, (size_t)out->width * sizeof(uint16_t));
        cpu_complete(ops, policy, error);
        return ESP_OK;
    }
    for (uint32_t y = 0; y < out->height; ++y) {
        const uint16_t *back = background->pixels + (size_t)y * background->stride_pixels;
        const uint16_t *front = foreground->pixels + (size_t)y * foreground->stride_pixels;
        uint16_t *row = out->pixels + (size_t)y * out->stride_pixels;
        for (uint32_t x = 0; x < out->width; ++x) {
            const unsigned r = ((front[x] >> 11) * alpha + (back[x] >> 11) * (255 - alpha) + 127) / 255;
            const unsigned g = (((front[x] >> 5) & 63) * alpha + ((back[x] >> 5) & 63) * (255 - alpha) + 127) / 255;
            const unsigned b = ((front[x] & 31) * alpha + (back[x] & 31) * (255 - alpha) + 127) / 255;
            row[x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
    cpu_complete(ops, policy, error);
    return ESP_OK;
}
