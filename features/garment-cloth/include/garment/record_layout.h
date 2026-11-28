#ifndef GARMENT_RECORD_LAYOUT_H
#define GARMENT_RECORD_LAYOUT_H

/* Shared GPU/CPU/cook layout for garment vertex transfer records and _GARMENT vertex bindings.
 * Pure macro constants so both C11 and GLSL ES 3.00 include this header directly. */

/* Each sim vertex occupies 3 RGBA32F texels (12 floats) in the shared skinning palette:
 *   texel 0: (P_curr.x, P_curr.y, P_curr.z, q.x)
 *   texel 1: (P_rest.x, P_rest.y, P_rest.z, q.y)
 *   texel 2: (q.z,      q.w,      0,        0) */
#define GARMENT_RECORD_TEXELS 3
#define GARMENT_RECORD_FLOATS 12

#define GARMENT_REC_PCURR_OFF 0
#define GARMENT_REC_QX 3
#define GARMENT_REC_PREST_OFF 4
#define GARMENT_REC_QY 7
#define GARMENT_REC_QZ 8
#define GARMENT_REC_QW 9

/* Instance attribute location for per-actor palette slice (x0, y0 + 1, count, 0). */
#define GARMENT_PALETTE_LOC 15
/* 11-bit 1-based sim vertex id limit in the packed _GARMENT attribute. */
#define GARMENT_PALETTE_MAX 2047

/* Packed u16x4 _GARMENT attribute bit layout (two u32 halves lo = g.x | (g.y << 16), hi = g.z | (g.w << 16)):
 *   lo: [0..10]  v0 (11 bits, 1-based sim vertex)
 *       [11..21] v1 (11 bits)
 *       [22..31] w0 (10 bits, 0..1023)
 *   hi: [0..10]  v2 (11 bits)
 *       [11..20] w1 (10 bits, 0..1023)
 *       [21..30] w2 (10 bits, 0..1023)
 *       [31]     vmode flag (1 = 3-vertex quaternion transfer) */
#define GARMENT_BIND_ID_BITS 11
#define GARMENT_BIND_ID_MASK 0x7FFu
#define GARMENT_BIND_WEIGHT_BITS 10
#define GARMENT_BIND_WEIGHT_MASK 0x3FFu
#define GARMENT_BIND_WEIGHT_MAX 1023
#define GARMENT_BIND_VMODE_BIT 0x80000000u

#define GARMENT_BIND_V0_SHIFT 0u
#define GARMENT_BIND_V1_SHIFT 11u
#define GARMENT_BIND_W0_SHIFT 22u
#define GARMENT_BIND_V2_SHIFT 0u
#define GARMENT_BIND_W1_SHIFT 11u
#define GARMENT_BIND_W2_SHIFT 21u

#endif
