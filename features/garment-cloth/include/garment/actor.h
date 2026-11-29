#ifndef GARMENT_ACTOR_H
#define GARMENT_ACTOR_H

#include "garment/cloth.h"
#include "garment/surface_transfer.h"
#include "garment/debug.h"
#include "skeletal/nt_skeletal.h"

typedef struct {
    const char *id;
    bool ready, finite;
    int pieces, vertices, render_vertices, missing_bindings, surface_faces;
    unsigned steps;
    float max_displacement_m, max_strain;
    /* With GarmentInput.measure, after the last substep: strain, the cloth beyond its max distance, inside its
       backstop or colliders, and the reference vertices a shape holds deeper than their max distance (cloth_measure). */
    float max_distance_excess_m, backstop_depth_m, held_depth_m, penetration_m;
    int held_vertices;
} GarmentStats;

/* GARMENT_JOINTS_MAX bounds the used joints plus their ancestors, which the actor interpolates. */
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
    float center[3]; /* In the bone's space. */
    float radius;
} GarmentSphere;
typedef struct {
    uint16_t a, b;
} GarmentCone;
/* One vertex of a corrective shape: rest-space deltas of the position and of the body direction (spec B.5), and the
   backstop at the corrective's key, measured like the rest one from the settled drape against the posed body. */
typedef struct {
    float delta[3], direction[3];
    ClothBackstop backstop;
} GarmentCorrective;
typedef struct GarmentAsset {
    const char *id;
    const ClothMesh *mesh;
    const GarmentSkin *skin;      /* Outfit bones. */
    const float (*direction)[3];  /* Body direction at rest, skinned like a normal. */
    /* The set's corrective_count shapes, corrective-major (k * vertices + i); NULL when every delta is zero. */
    const GarmentCorrective *corrective;
    ClothMaterial material;
    int render_vertices;
    float linear_inertia, angular_inertia;
} GarmentAsset;
typedef struct {
    const char *id;
    const GarmentBone *bones; /* Every joint a piece or a shape uses. */
    int bone_count;
    const GarmentSphere *spheres;
    int sphere_count;
    const GarmentCone *cones;
    int cone_count;
    const GarmentAsset *pieces;
    int piece_count;
    const char *const *corrective_names; /* Outfit-wide: every piece carries a shape for each, or none. */
    int corrective_count;
} GarmentSet;

/* Index of the named corrective in the set, for GarmentInput.corrective_weight; -1 when the set has none of that name. */
int garment_set_corrective(const GarmentSet *set, const char *name);

/* The corrective weights of one update share one reference with the rest: each in [0, 1] and their sum at most 1,
   past which the rest's coefficient would go negative. The sum may exceed 1 by this much float rounding. */
#define GARMENT_WEIGHT_SUM_TOLERANCE 1e-6F

/* Whether the set's corrective_count weights are an update's weights: each in [0, 1], their sum at most 1. */
bool garment_corrective_weights_valid(const GarmentSet *set, const float *weight);

typedef struct {
    const nt_skeletal_mat34_t *pose; /* Model-space joint matrices of the frame. */
    const float *world;              /* Actor root, column-major 4x4; its axes are normalized. */
    float dt;
    /* Start from the reference with no history: the first frame, a staged or seated placement, a cut or a teleport. */
    bool reset;
    bool render;
    const ClothConvex *convexes; /* World space: floor, seats, props. */
    int convex_count;
    /* r' = max(0, r * scale + bias) where the cooked r > 0, else 0: 1 and 0 simulate as cooked; scale 0 and bias 0 is
       kinematic and skips the solve. */
    float max_distance_scale, max_distance_bias;
    /* The set's corrective_count weights in [0, 1] summing to at most 1 (garment_corrective_weights_valid; index from
       garment_set_corrective), or NULL for all 0; other weights fail the update. The reference is
       skin(rest + sum_k weight_k delta_k), the body direction turns along the arcs toward each key's and the backstop
       blends toward each key's (README, "Correctives"); a weight change between frames is blended across the substeps
       as the joints are, so a ramp over a transition moves the reference smoothly. */
    const float *corrective_weight;
    /* Fill the stats' strain, max-distance, backstop and held measures (lab, probes, tests); costs a pass per frame. */
    bool measure;
} GarmentInput;

typedef struct {
    const GarmentSet *set;
    struct GarmentPiece *pieces;
    ClothVertexBasis *vertex_basis;
    nt_skeletal_mat34_t *palette; /* Submitted GPU palette records (one per proxy vertex). */
    int palette_count;
    uint64_t rig;
    int joint[GARMENT_BONES_MAX];       /* Skeleton joint of each outfit bone. */
    uint16_t chain[GARMENT_JOINTS_MAX]; /* Used joints and their ancestors, parents first. */
    int16_t chain_parent[GARMENT_JOINTS_MAX]; /* Chain position of each joint's parent; -1 at a root. */
    int chain_count;
    nt_skeletal_trs_t previous[GARMENT_JOINTS_MAX]; /* Parent-local transform of each chain joint at the last sample. */
    float root_q[4], root_t[3];         /* Root at the last sample. */
    float sim_root_q[4], sim_root_t[3]; /* Root at the last substep. */
    ClothSphere spheres[CLOTH_SHAPES];  /* Actor space at the last substep. */
    float corrective_weight[GARMENT_CORRECTIVES_MAX]; /* Weights of the last update, where the next one blends from. */
    float remainder, origin[3], prev_vel[3], prev_omega[3];
    bool velocity_known; /* prev_vel and prev_omega come from a timed frame since the last reset */
    bool primed;
    GarmentStats stats;
} GarmentActor;

/* Allow two 30 Hz frame intervals of catch-up before dropping time on a long stall. */
enum { GARMENT_SIM_HZ = 180, GARMENT_MAX_SUBSTEPS = GARMENT_SIM_HZ / 15 };
void garment_actor_clear(GarmentActor *actor);
bool garment_actor_prepare(GarmentActor *actor, const GarmentSet *set, const nt_skeletal_skeleton_t *skel);
/* An actor without a previous update resets whatever the input says. */
bool garment_actor_update(GarmentActor *actor, const GarmentSet *set, const nt_skeletal_skeleton_t *skel,
                          const GarmentInput *in);

/* One piece's cloth and its reference at the frame pose after the last update, for tools that read the solver;
   false for a piece out of range or an actor without an update. */
bool garment_actor_piece(const GarmentActor *actor, int piece, const ClothState **cloth, const ClothReference **reference);
/* The backstop (d, R) per vertex the solver used at the frame pose: blended by the corrective weights where a corrective
   weighs on the piece, else the mesh's; NULL for a piece out of range or an actor without an update. */
const ClothBackstop *garment_actor_backstop(const GarmentActor *actor, int piece);

/* A negative weight_joint shows the max-distance map; other values are skeleton joint indices. */
bool garment_actor_debug_lines(const GarmentActor *actor, const nt_skeletal_skeleton_t *skel,
                              const nt_skeletal_mat34_t *pose, unsigned layers, int weight_joint,
                              ClothDebugLine emit, void *user);

#endif
