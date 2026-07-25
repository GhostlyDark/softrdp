#ifndef RASTER_COVERAGE_H
#define RASTER_COVERAGE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct raster_coverage_span {
    int32_t left[4];
    int32_t right[4];
    int full_x0;
    int full_x1;
    uint8_t valid_rows;
} raster_coverage_span;

/*
 * first_x / first_y locate the first covered sub-sample in scanline order, in
 * QUARTER pixels measured from the pixel origin (both 0..3) -- not centred on
 * the pixel. Attribute centroid correction adds `off * (derivative >> n)` at a
 * coarse scale, so a centred offset would inject a constant half-pixel bias
 * that has nothing to do with where the coverage actually lies.
 *
 * The bit layout of `mask` is chosen so these fall straight out of the lowest
 * set bit:
 *
 *     0x01        0x02
 *           0x04        0x08
 *     0x10        0x20
 *           0x40        0x80
 *
 * Full coverage therefore yields first_x = first_y = 0, which makes the
 * correction term vanish on its own -- no special case is needed.
 */
typedef struct raster_coverage {
    uint8_t mask;
    uint8_t count;
    uint8_t first_x;
    uint8_t first_y;
} raster_coverage;

raster_coverage raster_coverage_evaluate(const raster_coverage_span *span, int x);

#endif
