/*
 * Portions of the internal-resolution scaling implementation are adapted
 * from Parallel-RDP.
 *
 * Copyright (c) 2020 Themaister
 * Used under the MIT License
 */

#include "pipeline.h"

#include <limits.h>
#include <string.h>

static int32_t interpolate_attribute(const raster_decoded_triangle *decoded,
                                     int32_t base,
                                     int32_t ddx,
                                     int32_t dde,
                                     int32_t ddy,
                                     int x,
                                     int y)
{
    const bool sign_dxhdy = decoded->position.dxhdy < 0;
    const bool do_offset = sign_dxhdy == decoded->position.flip;
    /* Both of these model hardware quantisations, so they snap at hardware
     * precision and the result is carried back into raster units. Snapping the
     * scaled value directly quantises to a fraction of a scanline and shifts
     * every attribute by a raster row for half of all triangles. */
    const int y_base = sr_shift_scaled(decoded->position.yh, 2u);
    const int dy = y - y_base;
    /* The offset latches the varyings at the last sub-row of the HARDWARE
     * scanline, so the count of sub-rows scales with the resolution. */
    const int ldflag = do_offset ? sr_hardware_subrows(3) : 0;
    const int subpixel_steps = (y << 2) + ldflag -
                               sr_snap_scaled(decoded->position.yh, 2u);
    /* The edge walker advances X at quarter-pixel precision and truncates the
     * slope on every step. A direct dy*dxhdy reconstruction can cross a texel
     * boundary even when the covered pixels are otherwise identical. */
    int64_t xh = (decoded->position.xh & ~1) +
                 (int64_t)subpixel_steps * ((decoded->position.dxhdy >> 2) & ~1);
    int32_t diff = 0;

    if (do_offset) {
        /* Three quarters of a HARDWARE scanline, and deliberately not scaled.
         * The offset it corrects for is expressed in the x nudge above, which
         * is scaled instead; scaling both would apply it twice. */
        const int32_t ddeh = dde & ~0x1ff;
        const int32_t ddyh = ddy & ~0x1ff;
        diff = ddeh - (ddeh >> 2) - ddyh + (ddyh >> 2);
    }

    const int base_x = (int)(xh >> 16);
    const int xfrac = (int)((xh >> 8) & 0xff);
    /* dy and (x - base_x) count raster steps, which are fractions of the
     * hardware step these derivatives describe. sr_scaled_steps keeps the whole
     * hardware steps at full precision instead of halving the derivative up
     * front and losing a bit on every one of them. xfrac is a fraction of a
     * raster pixel, so its correction uses the per-raster-step derivative. */
    int64_t value = (int64_t)base + sr_scaled_steps(dde, dy);
    value = ((value & ~0x1ffll) + diff -
             (int64_t)xfrac * ((sr_scaled_derivative(ddx) >> 8) & ~1)) & ~0x3ffll;
    value += sr_scaled_steps(ddx & ~0x1f, (int64_t)(x - base_x));
    if (value < INT32_MIN) {
        return INT32_MIN;
    }
    if (value > INT32_MAX) {
        return INT32_MAX;
    }
    return (int32_t)value;
}

void pipeline_setup_triangle_span(const rdp_primitive_state *primitive,
                                  int x_begin,
                                  int x_end,
                                  int y,
                                  rdp_span_work *work)
{
    if (!primitive || !work) {
        return;
    }

    const raster_decoded_triangle *decoded = &primitive->triangle;
    memset(work, 0, sizeof(*work));
    work->x_begin = x_begin;
    work->x_end = x_end;
    work->y = y;
    work->coverage.full_x0 = x_begin;
    work->coverage.full_x1 = x_end;
    /* Default: the whole span counts as fully covered, so the per-sample edges
     * are unreachable and carry the empty interval. Callers that have real edge
     * data overwrite work->coverage wholesale. */
    for (uint32_t row = 0; row < 4u; row++) {
        work->coverage.left[row] = RASTER_COVERAGE_NEVER_LEFT;
        work->coverage.right[row] = RASTER_COVERAGE_NEVER_RIGHT;
    }

    if (decoded->has_depth) {
        work->depth_fixed = interpolate_attribute(decoded,
                                                  decoded->depth.z,
                                                  decoded->depth.dzdx,
                                                  decoded->depth.dzde,
                                                  decoded->depth.dzdy,
                                                  x_begin,
                                                  y);
    }

    if (decoded->has_texture &&
        (primitive->color.needs_texel0 || primitive->color.needs_texel1 ||
         primitive->color.needs_lod_fraction)) {
        work->s_fixed = interpolate_attribute(decoded, decoded->texture.s,
                                              decoded->texture.dsdx,
                                              decoded->texture.dsde,
                                              decoded->texture.dsdy,
                                              x_begin, y);
        work->t_fixed = interpolate_attribute(decoded, decoded->texture.t,
                                              decoded->texture.dtdx,
                                              decoded->texture.dtde,
                                              decoded->texture.dtdy,
                                              x_begin, y);
        if (primitive->texture.perspective) {
            work->w_fixed = interpolate_attribute(decoded, decoded->texture.w,
                                                  decoded->texture.dwdx,
                                                  decoded->texture.dwde,
                                                  decoded->texture.dwdy,
                                                  x_begin, y);
        }
    }

    if (decoded->has_shade) {
        work->shade = decoded->shade;
        work->shade.r = interpolate_attribute(decoded, work->shade.r, work->shade.drdx, work->shade.drde, work->shade.drdy, x_begin, y);
        work->shade.g = interpolate_attribute(decoded, work->shade.g, work->shade.dgdx, work->shade.dgde, work->shade.dgdy, x_begin, y);
        work->shade.b = interpolate_attribute(decoded, work->shade.b, work->shade.dbdx, work->shade.dbde, work->shade.dbdy, x_begin, y);
        work->shade.a = interpolate_attribute(decoded, work->shade.a, work->shade.dadx, work->shade.dade, work->shade.dady, x_begin, y);
    }
}

void pipeline_setup_rectangle_span(int x_begin,
                                   int x_end,
                                   int y,
                                   int32_t s_fixed,
                                   int32_t t_fixed,
                                   int32_t dsdx_fixed,
                                   int32_t dtdx_fixed,
                                   rdp_span_work *work)
{
    if (!work) {
        return;
    }

    memset(work, 0, sizeof(*work));
    work->x_begin = x_begin;
    work->x_end = x_end;
    work->y = y;
    work->s_fixed = s_fixed;
    work->t_fixed = t_fixed;
    work->dsdx_fixed = dsdx_fixed;
    work->dtdx_fixed = dtdx_fixed;
}
