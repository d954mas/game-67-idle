#ifndef GARMENT_JOINT_CHAIN_H
#define GARMENT_JOINT_CHAIN_H

/* Joint-only particle chains bind named joints and colliders from a caller-owned preset. */

#include <stddef.h>

#ifdef _WIN32
#define LIN_CHAIN_EXPORT __declspec(dllexport)
#else
#define LIN_CHAIN_EXPORT
#endif

enum {
    LIN_CHAIN_LINKS = 6,     /* simulated joints per chain */
    LIN_CHAIN_MAX = 48,
    LIN_COLLIDER_MAX = 16,
    LIN_CHAIN_GROUPS = 2,    /* blend groups a clip can scale */
};

enum { LIN_GROUP_BREASTS, LIN_GROUP_HAIR };

/* Sphere on `joint`, or capsule from `joint` to `joint_end`. Offsets are model-space vectors
 * at bind from each joint to its end of the collider. */
typedef struct {
    const char *joint;
    const char *joint_end; /* NULL = sphere */
    float radius[2];       /* metres at the joint end and at joint_end */
    float offset[3];
    float offset_end[3];
} LinColliderDef;

/* A chain hangs from an animated `parent` joint. Each simulated joint is one link: its tail is
 * the next joint's head, the last link's tail is `tail`. Particles sit on the tails; each joint
 * turns so its link points at its particle. Directions and points are model space at bind
 * (Y up, +Z forward, metres). "Out" is the direction the chain may swing away from the body
 * (breasts: up); limits and spring axes are split along it. */
typedef struct {
    const char *name;
    const char *parent;
    const char *joint[LIN_CHAIN_LINKS]; /* root first; unused entries NULL */
    float tail[3];
    float out[3];
    int group;           /* LIN_GROUP_* */
    float side;          /* +1 left, -1 right, 0 centre: sign of the detune */
    float frequency[2];  /* Hz: swing along out, swing sideways */
    float damping[2];    /* ratio: 1 = no overshoot, 0.35 = one soft overshoot */
    float detune;        /* frequency x (1 + side * detune): left and right drift apart */
    float inertia[2];    /* share of the anchor's acceleration felt: [0] travel and turn of the body in
                            the world, [1] the clip's own motion */
    float gravity;       /* share of g pulling the particle down once the parent tips from bind */
    float drag;          /* 1/s: the particle trails her travel by drag * speed / (2 pi f)^2 */
    float limit[3];      /* radians from the limit baseline (animated when gravity_frame is zero): outward,
                            inward, sideways; the hard bound on how far the chain leaves its authored pose */
    float radius;        /* particle radius against colliders and the ground */
    /* Per-link scales, root first (0 reads as 1): a stiff root and a loose tip on one chain. */
    float link_frequency[LIN_CHAIN_LINKS];
    float link_damping[LIN_CHAIN_LINKS];
    float link_limit[LIN_CHAIN_LINKS];
    float link_radius[LIN_CHAIN_LINKS];
    float gravity_frame[LIN_CHAIN_LINKS]; /* 0 = animated link; 1 = model-space world down, with yaw retained between */
    unsigned colliders;  /* bit i: collider i pushes this chain */
    float blend;         /* 0 = animated pose, 1 = full simulation */
} LinChainDef;

typedef struct {
    const char *name;
    int chain_count, collider_count;
    LinChainDef chain[LIN_CHAIN_MAX];
    LinColliderDef collider[LIN_COLLIDER_MAX];
    float step_hz;           /* fixed step */
    int max_steps;           /* per frame; time beyond it is dropped */
    float speed_limit;       /* m/s of world travel felt as inertia; the rest is carried rigidly */
    float teleport_distance; /* metres per frame */
    float teleport_angle;    /* radians of yaw per frame */
    float warmup;            /* seconds after a reset with inertia off */
    int ground;              /* 1: particles stay above the plane through the model origin (her feet) */
    float push_speed;        /* m/s a collider may move a particle; 0 = 3 (a thigh in a sprint) */
} LinChainPreset;

/* State. Fixed size: allocate statically; tools may use lin_chains_size(). */
typedef struct {
    const LinChainPreset *preset;
    int ready;
    int chain_count;
    int parent[LIN_CHAIN_MAX], links[LIN_CHAIN_MAX];
    int joint[LIN_CHAIN_MAX][LIN_CHAIN_LINKS];
    int collider_joint[LIN_COLLIDER_MAX][2];
    float tail_local[LIN_CHAIN_MAX][3];
    float out_local[LIN_CHAIN_MAX][3];
    float down_local[LIN_CHAIN_MAX][3];
    float collider_local[LIN_COLLIDER_MAX][2][3];
    float length[LIN_CHAIN_MAX][LIN_CHAIN_LINKS];
    /* dynamics, world axes, relative to the animated particle position */
    float r[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3];
    float r_prev[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3];
    float u[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3];
    float anchor_world_v[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3];
    float anchor_local_v[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3];
    /* the previous frame, model space, for sub-step interpolation */
    float prev_target[LIN_CHAIN_MAX][LIN_CHAIN_LINKS + 1][3];
    float prev_collider[LIN_COLLIDER_MAX][2][3];
    float step_target[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3]; /* model space at the last sub-step */
    float prev_world[16];
    float root_velocity[2][3];
    float yaw, yaw_rate[2];
    float accumulator, warm;
    int primed;
    /* output of the last step */
    float out_model[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][12];
    float out_offset[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3];
} LinChains;

/* Returns the joint index of `name`, or -1. */
typedef int (*LinJointFind)(void *user, const char *name);

LIN_CHAIN_EXPORT size_t lin_chains_size(void);
/* Binds preset names to joints. `rest` = model-space bind matrices of all joints, 3x4 row-major
 * (rotation | translation, the layout of nt_skeletal_mat34_t). Returns the number of names not
 * found; chains and colliders with a missing name are dropped. The preset must outlive `state`. */
LIN_CHAIN_EXPORT int lin_chains_bind(LinChains *state, const LinChainPreset *preset, LinJointFind find, void *user,
                                     const float (*rest)[12], int joint_count);
/* Next step re-seats every particle on the pose and warms up. */
LIN_CHAIN_EXPORT void lin_chains_reset(LinChains *state);
/* Once per drawn frame, after the clips are sampled and forward kinematics ran, before any
 * correction. `world` = model to world, column-major (the matrix she is drawn with); `model` =
 * the animated model-space matrices of all joints (3x4 row-major). `group_blend` scales each
 * chain's blend by its group (LIN_CHAIN_GROUPS values, NULL = all 1): a clip lowers the breasts
 * while carrying, a close-up raises nothing. dt <= 0 holds the last result (pause). */
LIN_CHAIN_EXPORT void lin_chains_step(LinChains *state, const float world[16], const float (*model)[12],
                                      int joint_count, float dt, const float *group_blend);
/* Writes the simulated joints' model matrices (turned links, moved heads) over `model`. The
 * preset's chain joints have no other children, so nothing else needs forward kinematics. */
LIN_CHAIN_EXPORT void lin_chains_pose(const LinChains *state, float (*model)[12], int joint_count);
/* Translation-only fallback for a renderer that adds model-space offsets to joints
 * (RenderBoneOffset): each simulated joint moves by its particle's displacement, which places
 * the link's tail exactly and shears the rest of the link. Returns the count written. */
LIN_CHAIN_EXPORT int lin_chains_offsets(const LinChains *state, int *joint, float (*offset)[3], int max);

#endif
