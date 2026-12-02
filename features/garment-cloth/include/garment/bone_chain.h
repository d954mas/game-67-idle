#ifndef GARMENT_BONE_CHAIN_H
#define GARMENT_BONE_CHAIN_H

/* Y-up particle chains bind preset joint names to the caller's skeleton. */
#ifndef GARMENT_CHAIN_SURFACE
#define GARMENT_CHAIN_SURFACE 0
#endif

#include <stddef.h>

#ifdef _WIN32
#define LIN_CHAIN_EXPORT __declspec(dllexport)
#else
#define LIN_CHAIN_EXPORT
#endif

enum {
    LIN_CHAIN_LINKS = 6,     /* simulated joints per chain */
    LIN_CHAIN_MAX = 48,      /* a 24-ring gown + 6 peplum + 2 breasts + 3 hair, with room */
    LIN_COLLIDER_MAX = 16,
    LIN_NEIGHBOUR_MAX = 64,
    LIN_CHAIN_GROUPS = 4,    /* blend groups a clip can scale */
    LIN_FOLLOW_SOURCES = 4,  /* follow, follow_alt, follow_lower[2] */
    LIN_SURFACE_MAX = GARMENT_CHAIN_SURFACE ? 4096 : 4,
    LIN_SURFACE_TRIANGLE_MAX = LIN_SURFACE_MAX * 2,
};

enum { LIN_GROUP_BREASTS, LIN_GROUP_SKIRT, LIN_GROUP_PEPLUM, LIN_GROUP_HAIR };

/* Sphere on `joint`, or capsule from `joint` to `joint_end`. Offsets are model-space vectors
 * at bind from each joint to its end of the collider. */
typedef struct {
    const char *joint;
    const char *joint_end; /* NULL = sphere */
    float radius[2];       /* metres at the joint end and at joint_end */
    float offset[3];
    float offset_end[3];
    int surface_inside; /* Surface contacts keep this limb inside the garment. */
    float surface_radius[2]; /* Positive values override the particle radii for skinned-surface contacts. */
} LinColliderDef;

/* A chain hangs from an animated `parent` joint. Each simulated joint is one link: its tail is
 * the next joint's head, the last link's tail is `tail`. Particles sit on the tails; each joint
 * turns so its link points at its particle. Directions and points are model space at bind
 * (Y up, +Z forward, metres). "Out" is the direction the chain may swing away from the body
 * (skirt: outward from the legs; breasts: up); limits and spring axes are split along it. */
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
                            inward, sideways; the hard bound on how far the cloth leaves its authored pose */
    float radius;        /* particle radius against colliders and the ground */
    /* Per-link scales, root first (0 reads as 1): a stiff waist and a loose hem on one chain. */
    float link_frequency[LIN_CHAIN_LINKS];
    float link_damping[LIN_CHAIN_LINKS];
    float link_limit[LIN_CHAIN_LINKS];
    float link_radius[LIN_CHAIN_LINKS];
    float gravity_frame[LIN_CHAIN_LINKS]; /* 0 = animated link; 1 = model-space world down, with yaw retained between */
    unsigned colliders;  /* bit i: collider i pushes this chain */
    int push_in_plane;   /* 1 (hem panels): colliders push the particle only outward and only within its
                            out swing plane, so a panel over a rising thigh lifts instead of sliding off
                            to either side or being pushed into the body */
    const char *follow;  /* joint whose turn relative to the parent the target shares, or NULL */
    float follow_share;
    /* Per-link share of that hinge, root first; all zero = every link 1. A panel over the thigh follows it
     * to the knee and hangs from there: {1, 1, 1, 0, 0, 0}. */
    float follow_link[LIN_CHAIN_LINKS];
    int follow_baseline; /* 1: the limits measure from the followed pose, so a tight limit rides on the thigh */
    float follow_onset[2]; /* radians the follow joint turns from its bind before the follow starts and where it is
                              full; {0, 0} = always full. A stride leaves the panel to the cloth, a seat or a kick not */
    float follow_limit;  /* scale of `limit` at full follow (0 reads as 1): a loose gown hugs the thigh it lies on */
    int follow_skin;     /* 1: instead of the outward hinge, each link's direction blends (by share x follow_link)
                            toward the direction it has skinned rigidly to the follow joint: the panel lies on the
                            thigh in any turn of it, sitting, kicking, crossing */
    /* follow_skin only. A second joint (the other thigh): each chain point is carried by both rigid copies, weighted
     * by how far each joint swings out into the chain (squared), so a centre panel rides on whichever leg pushes it. */
    const char *follow_alt;
    /* follow_skin only: chain points from index follow_lower_from (0 = root head; unset = none) ride on these joints
     * instead, weighted the same way: a long panel lies on the thigh above the knee and on the shin below it. */
    const char *follow_lower[2];
    int follow_lower_from;
    int follow_onset_swing; /* follow_skin: 1 = follow_onset measures how far the follow joint lifts the root link
                               toward `out` (elevation, 0..90 degrees), not its whole turn: a side panel rides on a
                               side kick, not on a seated thigh that passes under it */
    float blend;         /* 0 = animated pose, 1 = full simulation */
} LinChainDef;

/* Soft distance link between the particles of two neighbouring chains (same link index). */
typedef struct {
    int a, b;
    float stiffness; /* 0..1: share of the error closed per iteration, per 1/120 s step */
} LinNeighbourDef;

typedef struct {
    float position[3], normal[3];
    const char *joint[4];
    float weight[4];
    unsigned colliders;
    int separate_bind;
    float bind_position[4][3]; /* Exact barycentric skin samples can have a bind point per influence. */
} LinSurfaceSample;

typedef struct {
    unsigned short sample[3];
} LinSurfaceTriangle;

/* Sparse skin samples constrain the drawn cloth, independently of its spring cage. */
typedef struct {
    const LinSurfaceSample *samples;
    int count, iterations;
    float margin, max_offset, max_stretch, release;
    const LinSurfaceTriangle *triangles;
    int triangle_count;
    float feedback; /* 0..1: contact correction transferred into the spring state. */
} LinSurfaceDef;

typedef struct {
    int samples, unresolved, saturated;
    float penetration, offset, stretch;
} LinSurfaceStats;

typedef struct {
    const char *name;
    int chain_count, collider_count, neighbour_count;
    LinChainDef chain[LIN_CHAIN_MAX];
    LinColliderDef collider[LIN_COLLIDER_MAX];
    LinNeighbourDef neighbour[LIN_NEIGHBOUR_MAX];
    float step_hz;           /* fixed step */
    int max_steps;           /* per frame; time beyond it is dropped */
    float speed_limit;       /* m/s of world travel felt as inertia; the rest is carried rigidly */
    float teleport_distance; /* metres per frame */
    float teleport_angle;    /* radians of yaw per frame */
    float warmup;            /* seconds after a reset with inertia off */
    int ground;              /* 1: particles stay above the ground plane (floor-length hems, trains) */
    float push_speed;        /* m/s a collider may move a particle; 0 = 3 (a thigh in a sprint). A
                                long hem near swinging shins needs more */
    const LinSurfaceDef *surface; /* NULL retains the particle-only contract. */
} LinChainPreset;

/* State. Fixed size: allocate statically; tools may use lin_chains_size(). */
typedef struct {
    const LinChainPreset *preset;
    int ready;
    int chain_count;
    int parent[LIN_CHAIN_MAX], links[LIN_CHAIN_MAX], follow[LIN_CHAIN_MAX];
    int follow_src[LIN_CHAIN_MAX][LIN_FOLLOW_SOURCES]; /* follow, follow_alt, follow_lower[0..1]; -1 = none */
    int follow_knee[LIN_CHAIN_MAX][2]; /* the knee under follow and follow_alt (their "Leg" child); -1 = none */
    float knee_local[LIN_CHAIN_MAX][2][LIN_CHAIN_LINKS + 1][3]; /* bind chain points in each knee's frame */
    int joint[LIN_CHAIN_MAX][LIN_CHAIN_LINKS];
    int collider_joint[LIN_COLLIDER_MAX][2];
    float tail_local[LIN_CHAIN_MAX][3];
    float out_local[LIN_CHAIN_MAX][3];
    float down_local[LIN_CHAIN_MAX][3];
    float follow_rest[LIN_CHAIN_MAX][LIN_FOLLOW_SOURCES][9];
    float follow_local[LIN_CHAIN_MAX][LIN_FOLLOW_SOURCES][LIN_CHAIN_LINKS + 1][3]; /* bind chain points per source frame */
    float follow_ramp[LIN_CHAIN_MAX]; /* 0..1: how far the follow is engaged this frame */
    float follow_carry[LIN_CHAIN_MAX][LIN_CHAIN_LINKS + 1][3]; /* model space: the follow's held move of each target point */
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
    float prev_limit[LIN_CHAIN_MAX][LIN_CHAIN_LINKS + 1][3];
    float prev_collider[LIN_COLLIDER_MAX][2][3];
    float step_target[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3]; /* model space at the last sub-step */
    float prev_world[16];
    float root_velocity[2][3];
    float yaw, yaw_rate[2];
    float accumulator, warm;
    int primed;
    int ground_set;       /* 0: the ground is the plane through the model origin (her feet) */
    float ground_y;       /* world Y of the ground when ground_set */
    int seat_set;
    float seat[5];        /* model space: top Y, X min, X max, Z min, Z max (lin_chains_set_seat) */
    /* output of the last step */
    float out_model[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][12];
    float out_offset[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3];
    int surface_count;
    int surface_joint[LIN_SURFACE_MAX][4];
    int surface_chain[LIN_SURFACE_MAX][4], surface_link[LIN_SURFACE_MAX][4];
    float surface_local[LIN_SURFACE_MAX][4][3];
    float surface_tangent[LIN_SURFACE_MAX][2][4][3];
    float surface_bind_area[LIN_SURFACE_TRIANGLE_MAX];
    float surface_offset[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3];
    float surface_previous_point[LIN_SURFACE_MAX][3];
    float surface_previous_normal[LIN_SURFACE_MAX][3];
    float surface_previous_collider[LIN_COLLIDER_MAX][2][3];
    int surface_previous_valid;
    int surface_invalid; /* Current pose triangles that are inverted, degenerate, or below the bind-area floor. */
    LinSurfaceStats surface_stats;
    /* Per-instance scratch exceeds the WebAssembly stack; binding can reuse the base points. */
    struct {
        float base[LIN_SURFACE_MAX][3], normal[LIN_SURFACE_MAX][3], denominator[LIN_SURFACE_MAX];
    } surface_scratch;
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
/* Ground for presets with `ground`: world Y of the floor under her. Without a call the plane runs
 * through the model origin of each frame's `world`, which is her feet. */
LIN_CHAIN_EXPORT void lin_chains_set_ground(LinChains *state, float world_y);
/* A seat under her, model space: {top Y, X min, X max, Z min, Z max}. Every chain particle over that
 * footprint stays above the top, so a seated skirt lies on the cushion instead of hanging through it.
 * NULL removes it. Works with or without the preset's `ground`. */
LIN_CHAIN_EXPORT void lin_chains_set_seat(LinChains *state, const float *seat);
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
/* Number of current-pose surface triangles the topology guard could not validate. */
LIN_CHAIN_EXPORT int lin_chains_surface_invalid(const LinChains *state);
/* Translation-only fallback for a renderer that adds model-space offsets to joints
 * (RenderBoneOffset): each simulated joint moves by its particle's displacement, which places
 * the link's tail exactly and shears the rest of the link. Returns the count written. */
LIN_CHAIN_EXPORT int lin_chains_offsets(const LinChains *state, int *joint, float (*offset)[3], int max);

#endif
