#ifndef BODY_SYNC_FUZZ_COMMON_H
#define BODY_SYNC_FUZZ_COMMON_H

/* Shared by the libFuzzer harnesses. A harness started with FUZZ_SEED_DIR set writes packets
   its feature's real encoders produce into that folder and exits, so a corpus starts from bytes
   an honest peer sends rather than from nothing. An invariant that fails aborts, which the
   fuzzer reports as a crash with its input. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FUZZ_CHECK(condition)                                                                                          \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            fprintf(stderr, "invariant failed: %s (%s:%d)\n", #condition, __FILE__, __LINE__);                         \
            abort();                                                                                                   \
        }                                                                                                              \
    } while (0)

static inline const char *fuzz_seed_dir(void) {
    const char *dir = getenv("FUZZ_SEED_DIR");
    return dir && dir[0] ? dir : NULL;
}

static inline void fuzz_seed_write(const char *name, uint32_t index, const uint8_t *data, size_t size) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s-%03u", fuzz_seed_dir(), name, (unsigned)index);
    FILE *file = fopen(path, "wb");
    if (!file || fwrite(data, 1, size, file) != size || fclose(file) != 0) {
        fprintf(stderr, "cannot write seed %s\n", path);
        exit(1);
    }
}

/* splitmix64: the seeds are the same on every run. */
static inline uint64_t fuzz_rand(uint64_t *state) {
    uint64_t z = (*state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static inline float fuzz_unit(uint64_t *state) { return (float)(fuzz_rand(state) >> 40) / (float)(1u << 24); }

/* A unit quaternion from three uniform draws. */
static inline void fuzz_quat(uint64_t *state, float q[4]) {
    float a[4], n = 0.0f;
    for (int i = 0; i < 4; i++) {
        a[i] = fuzz_unit(state) * 2.0f - 1.0f;
        n += a[i] * a[i];
    }
    if (n < 1e-6f) {
        a[3] = 1.0f;
        n = 1.0f;
    }
    float s = 1.0f / sqrtf(n);
    for (int i = 0; i < 4; i++) {
        q[i] = a[i] * s;
    }
}

static inline int fuzz_same_float(float a, float b) { return memcmp(&a, &b, sizeof(a)) == 0; }

/* The angle in radians between two rotations (q and -q are one), each read as its direction in
   double, so a length off 1 is no turn; 4 (past any angle) for a zero quaternion. */
static inline double fuzz_rotation_angle(const float a[4], const float b[4]) {
    double dot = 0.0, na = 0.0, nb = 0.0;
    for (int i = 0; i < 4; i++) {
        dot += (double)a[i] * (double)b[i];
        na += (double)a[i] * (double)a[i];
        nb += (double)b[i] * (double)b[i];
    }
    if (!(na > 0.0 && nb > 0.0)) {
        return 4.0;
    }
    double c = fabs(dot) / sqrt(na * nb);
    return 2.0 * acos(c < 1.0 ? c : 1.0);
}

/* A little-endian float as the wire carries it. */
static inline float fuzz_get_f32(const uint8_t *p) {
    uint32_t bits = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

#endif
