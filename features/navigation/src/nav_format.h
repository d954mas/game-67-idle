#ifndef NT_NAVIGATION_NAV_FORMAT_H
#define NT_NAVIGATION_NAV_FORMAT_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define NAV_BLOB_MAGIC       0x3156414Eu /* 'N','A','V','1' */
#define NAV_BLOB_VERSION     1u
#define NAV_BLOB_ENDIAN_TAG  0x01020304u

/* Fixed-layout header read/written byte-wise via memcpy so unaligned buffers are safe. */
typedef struct {
    uint32_t magic;
    uint16_t format_version;
    uint16_t poly_ref_bits;
    uint32_t detour_version;
    uint32_t endian_tag;
    uint32_t payload_crc32;
    uint32_t total_size;
    uint32_t source_hash;
    float agent_radius;
    float agent_height;
    float agent_max_climb;
    float agent_max_slope_deg;
    float cell_size;
    float cell_height;
    float orig[3];
    float tile_width;
    float tile_height;
    uint32_t max_tiles;
    uint32_t max_polys;
    uint32_t tile_dir_offset;
    uint32_t tile_count;
    uint32_t tile_data_offset;
    uint32_t tile_data_size;
} nav_blob_header_t;

typedef struct {
    uint32_t offset; /* relative to start of blob */
    uint32_t size;
} nav_tile_entry_t;

static inline uint32_t nav_align4_u32(uint32_t v) {
    return (v + 3u) & ~3u;
}

static inline uint32_t nav_crc32(const uint8_t *data, uint32_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static inline bool nav_finite3(float x, float y, float z) {
    return isfinite(x) && isfinite(y) && isfinite(z);
}

static inline bool nav_checked_add_u32(uint32_t a, uint32_t b, uint32_t *out) {
    if (b > UINT32_MAX - a) { return false; }
    *out = a + b;
    return true;
}

static inline bool nav_checked_mul_u32(uint32_t a, uint32_t b, uint32_t *out) {
    if (a != 0u && b > UINT32_MAX / a) { return false; }
    *out = a * b;
    return true;
}

#endif
