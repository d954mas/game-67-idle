#ifndef NT_NAVIGATION_NAV_FORMAT_H
#define NT_NAVIGATION_NAV_FORMAT_H

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#define NAV_BLOB_MAGIC   0x3256414Eu /* 'N','A','V','2' */
#define NAV_BLOB_VERSION 2u

#define NAV_POLY_FLAG_GROUND ((uint16_t)(1u << 0))

/* Layout: nav_header_t -> nav_tile_entry_t[tile_count] -> 4-byte-aligned Detour tile blobs. */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t poly_ref_bits;
    uint32_t detour_version;
    uint32_t total_size;
    float orig[3];
    float tile_size;
    uint32_t max_tiles;
    uint32_t max_polys;
    uint32_t tile_count;
} nav_header_t;

typedef struct {
    uint32_t offset;
    uint32_t size;
} nav_tile_entry_t;

static inline uint32_t nav_align4_u32(uint32_t v) {
    return (v + 3u) & ~3u;
}

static inline bool nav_finite3(float x, float y, float z) {
    return isfinite(x) && isfinite(y) && isfinite(z);
}

static inline uint32_t nav_log2_pow2(uint32_t v) {
    uint32_t bits = 0u;
    while (v > 1u) {
        v >>= 1u;
        ++bits;
    }
    return bits;
}

/* Detour 32-bit dtPolyRef reserves at least 10 salt bits, leaving at most 22 for tile + poly. */
static inline bool nav_valid_poly_budget(uint32_t max_tiles, uint32_t max_polys) {
    if (max_tiles == 0u || max_polys == 0u ||
        max_tiles > (uint32_t)INT_MAX || max_polys > (uint32_t)INT_MAX) {
        return false;
    }
    if ((max_tiles & (max_tiles - 1u)) != 0u || (max_polys & (max_polys - 1u)) != 0u) {
        return false;
    }
    return nav_log2_pow2(max_tiles) + nav_log2_pow2(max_polys) <= 22u;
}

#endif
