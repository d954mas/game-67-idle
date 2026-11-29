#ifndef GARMENT_GARMENT_H
#define GARMENT_GARMENT_H

#include "skeletal/nt_skeletal.h"

#include <stdbool.h>
#include <stdint.h>

enum {
    CLOTH_VERTICES = 512,
    CLOTH_EDGES = 1536,
    CLOTH_SHAPES = 64,
    CLOTH_CONVEXES = 8,
    CLOTH_CONVEX_PLANES = 48
};

enum {
    CLOTH_EDGE_WARP = 0,
    CLOTH_EDGE_WEFT = 1,
    CLOTH_EDGE_DIAG = 2
};

typedef struct { uint16_t a, b, c; } ClothFace;
/* c,d are opposite vertices of an interior hinge; d < 0 marks a boundary. */
typedef struct {
    int a, b, c, d;
    float length, angle;
    uint8_t kind;
} ClothEdge;
/* pin is a vertex with max distance 0, or -1 on an island without one. */
typedef struct { int pin; float max_length; } ClothTether;
/* A sphere of radius R whose centre stands d + R behind the reference along the body direction (m). R = 0 is off;
   R = +INFINITY is the half-space behind the plane at d, the form a flat or concave body takes. */
typedef struct { float d, R; } ClothBackstop;

typedef struct {
    int vertices, faces, edges;
    const float (*rest)[3];
    const float *inv_area;
    const ClothFace *face;
    const ClothEdge *edge;
    const ClothTether *tether; /* Optional. */
    const float *max_distance; /* r (m): how far a vertex may leave its reference; 0 is kinematic. */
    const ClothBackstop *backstop;
} ClothMesh;

typedef struct {
    float density, stretch, bend, drag, thickness;
    int iterations;
    float max_edge_strain;
    float aero_drag;
    float weft_stretch_scale;
    float diag_stretch_scale;
    float weft_bend_scale;
    float weft_max_strain;
    float friction;
    float compression_limit;
} ClothMaterial;

/* Where each vertex's skinned pose is this substep, and the unit direction from the cloth toward the body. */
typedef struct { float x[3], b[3]; } ClothReference;
/* A collision sphere at its current and previous substep centres (simulation space, m). */
typedef struct { float c[3], prev[3], r; } ClothSphere;
/* The round cone that joins two spheres. A sphere in no cone collides on its own. */
typedef struct { uint8_t a, b; } ClothCone;
/* Inside satisfies n . x + d <= 0 for every plane; n need not be unit. One plane is a half space. */
typedef struct {
    int plane_count;
    float planes[CLOTH_CONVEX_PLANES][4];
} ClothConvex;

typedef struct {
    const ClothSphere *spheres;
    int sphere_count;
    const ClothCone *cones;
    int cone_count;
    const ClothConvex *convexes;
    int convex_count;
    /* Optional rigid map taking a convex-fixed point from its previous-substep position to its current one, rows
       [R | t]; NULL is a convex at rest in simulation space. */
    const float (*convex_move)[4];
} ClothShapes;

typedef struct {
    float linear_vel[3];
    float linear_accel[3];
    float angular_vel[3];
    float angular_accel[3];
    float linear_inertia;
    float angular_inertia;
} ClothFrame;

/* Lightweight pointer view into caller-owned or actor-owned position and velocity buffers. */
typedef struct {
    const ClothMesh *mesh;
    float (*x)[3];
    float (*velocity)[3];
    bool frame_valid;
} ClothState;

typedef struct {
    float stretch, speed;
    float penetration;
    float max_distance_excess_m;
    float backstop_depth_m;
    int held_vertices;
    float held_depth_m;
    bool finite;
} ClothMetrics;

typedef struct {
    float r0_t[3][3]; /* Transpose of orthonormal rest frame R_0 = [T_0, B_0, N_0]. */
    float p0[3];      /* Rest vertex position in local/actor space (m). */
    int ref_neighbor; /* Neighbor vertex index defining tangent orientation. */
} ClothVertexBasis;

/* Solver entry points. All points are in one Y-up meter space sampled at the substep end. */
void cloth_reset(ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, const ClothReference *ref,
                 const float *max_distance, const ClothBackstop *backstop, const ClothShapes *shapes);
void cloth_step(ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, float dt, const ClothFrame *frame,
                const ClothReference *ref, const float *max_distance, const ClothBackstop *backstop,
                const ClothShapes *shapes);
ClothMetrics cloth_measure(const ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, const ClothReference *ref,
                           const float *max_distance, const ClothBackstop *backstop, const ClothShapes *shapes);

/* Surface transfer: rest-pose orthonormal frames and packed 12-float vertex transfer records. */
bool cloth_vertex_frames_prepare(const ClothMesh *mesh, ClothVertexBasis *out);
bool cloth_vertex_quats_eval(const ClothMesh *mesh, const ClothVertexBasis *basis,
                             const float posed[][3], nt_skeletal_mat34_t *out_palette);

typedef struct {
    const char *id;
    bool ready, finite;
    int pieces, vertices, missing_bindings, palette_count;
    unsigned steps;
    float max_displacement_m, max_strain;
    float max_distance_excess_m, backstop_depth_m, held_depth_m, penetration_m;
    int held_vertices;
} GarmentStats;

enum { GARMENT_PIECES_MAX = 8, GARMENT_BONES_MAX = 160, GARMENT_JOINTS_MAX = 128, GARMENT_CORRECTIVES_MAX = 16 };

typedef struct {
    const char *name;
    float inverse_bind[12];
} GarmentBone;

typedef struct {
    uint16_t bone[4];
    float weight[4];
} GarmentSkin;

typedef struct {
    uint16_t bone;
    float center[3];
    float radius;
} GarmentSphere;

typedef struct {
    uint16_t a, b;
} GarmentCone;

typedef struct {
    float delta[3], direction[3];
    ClothBackstop backstop;
} GarmentCorrective;

typedef struct GarmentAsset {
    const char *id;
    const ClothMesh *mesh;
    const GarmentSkin *skin;
    const float (*direction)[3];
    const GarmentCorrective *corrective;
    ClothMaterial material;
    float linear_inertia, angular_inertia;
} GarmentAsset;

typedef struct {
    const char *id;
    const GarmentBone *bones;
    int bone_count;
    const GarmentSphere *spheres;
    int sphere_count;
    const GarmentCone *cones;
    int cone_count;
    const GarmentAsset *pieces;
    int piece_count;
    const char *const *corrective_names;
    int corrective_count;
} GarmentSet;

int garment_set_corrective(const GarmentSet *set, const char *name);

#define GARMENT_WEIGHT_SUM_TOLERANCE 1e-6F
bool garment_corrective_weights_valid(const GarmentSet *set, const float *weight);

typedef struct {
    const nt_skeletal_mat34_t *pose;
    const float *world;
    float dt;
    bool reset;
    bool render;
    const ClothConvex *convexes;
    int convex_count;
    const float *corrective_weight;
    bool measure;
} GarmentInput;

struct GarmentPiece;

typedef struct {
    const GarmentSet *set;
    void *arena;
    struct GarmentPiece *pieces;
    ClothVertexBasis *vertex_basis;
    nt_skeletal_mat34_t *palette;
    int palette_count;
    bool frames_ready;
    uint64_t rig;
    int joint[GARMENT_BONES_MAX];
    uint16_t chain[GARMENT_JOINTS_MAX];
    int16_t chain_parent[GARMENT_JOINTS_MAX];
    int chain_count;
    nt_skeletal_trs_t previous[GARMENT_JOINTS_MAX];
    float root_q[4], root_t[3];
    float sim_root_q[4], sim_root_t[3];
    ClothSphere spheres[CLOTH_SHAPES];
    float corrective_weight[GARMENT_CORRECTIVES_MAX];
    float remainder, origin[3], prev_vel[3], prev_omega[3];
    bool velocity_known;
    bool primed;
    GarmentStats stats;
} GarmentActor;

enum { GARMENT_SIM_HZ = 180, GARMENT_MAX_SUBSTEPS = GARMENT_SIM_HZ / 15 };

void garment_actor_clear(GarmentActor *actor);
bool garment_actor_prepare(GarmentActor *actor, const GarmentSet *set, const nt_skeletal_skeleton_t *skel);
bool garment_actor_update(GarmentActor *actor, const GarmentSet *set, const nt_skeletal_skeleton_t *skel,
                          const GarmentInput *in);
bool garment_actor_piece(const GarmentActor *actor, int piece, const ClothState **cloth, const ClothReference **reference);
const ClothBackstop *garment_actor_backstop(const GarmentActor *actor, int piece);

/* Cooked outfit blob format (version 5). */
#define GARMENT_BLOB_TAG(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
#define GARMENT_BLOB_MAGIC GARMENT_BLOB_TAG('G', 'R', 'M', 'T')
enum { GARMENT_BLOB_VERSION = 5, GARMENT_BLOB_ALIGN = 16, GARMENT_BLOB_OUTFIT = 0xFFFF };

#define GARMENT_SECTION_STRINGS GARMENT_BLOB_TAG('S', 'T', 'R', 'S')
#define GARMENT_SECTION_BONES GARMENT_BLOB_TAG('B', 'O', 'N', 'E')
#define GARMENT_SECTION_SPHERES GARMENT_BLOB_TAG('S', 'P', 'H', 'R')
#define GARMENT_SECTION_CONES GARMENT_BLOB_TAG('C', 'O', 'N', 'E')
#define GARMENT_SECTION_CORRECTIVE_NAMES GARMENT_BLOB_TAG('C', 'N', 'A', 'M')
#define GARMENT_SECTION_PIECE GARMENT_BLOB_TAG('P', 'I', 'E', 'C')
#define GARMENT_SECTION_REST GARMENT_BLOB_TAG('R', 'E', 'S', 'T')
#define GARMENT_SECTION_INV_AREA GARMENT_BLOB_TAG('I', 'N', 'V', 'A')
#define GARMENT_SECTION_FACES GARMENT_BLOB_TAG('F', 'A', 'C', 'E')
#define GARMENT_SECTION_EDGES GARMENT_BLOB_TAG('E', 'D', 'G', 'E')
#define GARMENT_SECTION_TETHERS GARMENT_BLOB_TAG('T', 'E', 'T', 'H')
#define GARMENT_SECTION_SKIN GARMENT_BLOB_TAG('S', 'K', 'I', 'N')
#define GARMENT_SECTION_MAX_DISTANCE GARMENT_BLOB_TAG('M', 'A', 'X', 'D')
#define GARMENT_SECTION_BACKSTOP GARMENT_BLOB_TAG('B', 'K', 'S', 'T')
#define GARMENT_SECTION_DIRECTION GARMENT_BLOB_TAG('B', 'D', 'I', 'R')
#define GARMENT_SECTION_CORRECTIVES GARMENT_BLOB_TAG('C', 'O', 'R', 'R')

typedef struct {
    uint32_t magic;
    uint16_t version, header_size;
    uint32_t size;
    uint32_t id;
    uint16_t piece_count, section_count;
} GarmentBlobHeader;

typedef struct {
    uint32_t tag;
    uint16_t piece;
    uint16_t stride;
    uint32_t offset, count;
} GarmentBlobSection;

typedef struct {
    uint32_t id;
    int32_t reserved;
    float linear_inertia, angular_inertia;
    ClothMaterial material;
} GarmentBlobPiece;

typedef struct {
    uint32_t name;
    float inverse_bind[12];
} GarmentBlobBone;

const GarmentSet *garment_asset_view(const void *blob, uint32_t size);
void garment_asset_free(const GarmentSet *set);

#endif
