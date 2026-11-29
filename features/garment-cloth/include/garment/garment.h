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

typedef struct { uint16_t a, b, c; } ClothFace;
/* Stretch edges are packed in three contiguous slices: [WARP | WEFT | DIAG]. */
typedef struct { uint16_t a, b; float length; } ClothStretchEdge;
/* Interior dihedral hinges packed in two contiguous slices: [WARP | OTHER].
   rest_geom is the Grinspun Discrete Shells factor clamp((A1 + A2) / (3 * L^2), 0.15, 2.0). */
typedef struct { uint16_t a, b, c, d; float rest_angle, rest_geom; } ClothBendHinge;
/* pin is a kinematic vertex index, or -1 on an island without one. */
typedef struct { int32_t pin; float max_length; } ClothTether;
/* Curvature backstop behind the reference along body direction b:
   k < 0 is off, k == 0 is a half-space plane at depth d, k > 0 is a sphere of radius 1/k at depth d. */
typedef struct { float d, k; } ClothBackstop;
/* Prebaked inverse rest-frame quaternion q0_inv (conjugate of unit xyzw rest frame [T0, B0, N0]) and tangent neighbor. */
typedef struct { float q0_inv[4]; uint16_t ref_neighbor, pad; } ClothRestBasis;

typedef struct {
    int vertices, kinematic_count, faces;
    int edges, warp_edges, weft_edges;
    int hinges, warp_hinges;
    const float (*rest)[3];
    const float *inv_area; /* 0.0F for [0..kinematic_count), positive 1/area for free vertices. */
    const ClothFace *face;
    const ClothStretchEdge *edge;
    const ClothBendHinge *hinge;
    const ClothTether *tether; /* Optional. */
    const float *max_distance; /* r (m): 0.0F for [0..kinematic_count), positive for free vertices. */
    const ClothBackstop *backstop;
    const ClothRestBasis *basis;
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

/* Solver entry points. All points are in one Y-up meter space sampled at the substep end.
 * A non-NULL max_distance override may tighten or pin free vertices, but baked kinematic pins keep inv_area == 0. */
void cloth_reset(ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, const ClothReference *ref,
                 const float *max_distance, const ClothBackstop *backstop, const ClothShapes *shapes);
void cloth_step(ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, float dt, const ClothFrame *frame,
                const ClothReference *ref, const float *max_distance, const ClothBackstop *backstop,
                const ClothShapes *shapes);
ClothMetrics cloth_measure(const ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, const ClothReference *ref,
                           const float *max_distance, const ClothBackstop *backstop, const ClothShapes *shapes);

/* Surface transfer: packed 12-float vertex transfer records from prebaked mesh->basis. */
bool cloth_vertex_quats_eval(const ClothMesh *mesh, const float posed[][3], nt_skeletal_mat34_t *out_palette);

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
    uint16_t bone[4];
    float weight[4];
} GarmentSkin;

typedef struct {
    uint16_t bone;
    float center[3];
    float radius;
} GarmentSphere;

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
    const char *const *bone_names;
    const nt_skeletal_mat34_t *inverse_binds;
    int bone_count;
    const GarmentSphere *spheres;
    int sphere_count;
    const ClothCone *cones;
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
    nt_skeletal_mat34_t *palette;
    int palette_count;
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

/* Cooked outfit blob format (version 6): fixed header with direct offsets, zero heap allocations on view. */
#define GARMENT_BLOB_MAGIC ((uint32_t)'G' | ((uint32_t)'R' << 8) | ((uint32_t)'M' << 16) | ((uint32_t)'T' << 24))
enum { GARMENT_BLOB_VERSION = 6, GARMENT_BLOB_ALIGN = 16 };

typedef struct {
    uint32_t magic;
    uint16_t version, header_size;
    uint32_t size;
    uint32_t id_off;
    uint16_t piece_count, bone_count;
    uint16_t sphere_count, cone_count;
    uint16_t corrective_count, pad;
    uint32_t strings_off, strings_size;
    uint32_t bone_names_off;
    uint32_t inverse_binds_off;
    uint32_t spheres_off;
    uint32_t cones_off;
    uint32_t corrective_names_off;
    uint32_t pieces_off;
    uint32_t reserved;
} GarmentBlobHeader;

typedef struct {
    uint32_t id_off;
    uint16_t vertices, kinematic_count;
    uint16_t faces, edges;
    uint16_t warp_edges, weft_edges;
    uint16_t hinges, warp_hinges;
    float linear_inertia, angular_inertia;
    ClothMaterial material;
    uint32_t rest_off;
    uint32_t inv_area_off;
    uint32_t faces_off;
    uint32_t edges_off;
    uint32_t hinges_off;
    uint32_t tethers_off;
    uint32_t max_distance_off;
    uint32_t backstop_off;
    uint32_t basis_off;
    uint32_t skin_off;
    uint32_t direction_off;
    uint32_t corrective_off;
} GarmentBlobPiece;

/* Caller-owned view storage populated in place by garment_view(); pointers target the blob directly. */
typedef struct {
    GarmentSet set;
    GarmentAsset pieces[GARMENT_PIECES_MAX];
    ClothMesh meshes[GARMENT_PIECES_MAX];
    const char *corrective_names[GARMENT_CORRECTIVES_MAX];
    const char *bone_names[GARMENT_BONES_MAX];
} GarmentView;

const GarmentSet *garment_view(const void *blob, uint32_t size, GarmentView *out);

#endif
