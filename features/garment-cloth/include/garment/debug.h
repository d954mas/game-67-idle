#ifndef GARMENT_DEBUG_H
#define GARMENT_DEBUG_H

#include "garment/garment.h"

enum {
    CLOTH_DEBUG_WEIGHTS = 1U,
    CLOTH_DEBUG_TETHERS = 2U,
    CLOTH_DEBUG_SHAPES = 4U,
    CLOTH_DEBUG_SKELETON = 8U,
    CLOTH_DEBUG_REFERENCE = 16U,
    CLOTH_DEBUG_MAX_DISTANCE = 32U,
    CLOTH_DEBUG_BACKSTOP = 64U
};

/* Endpoints are in the caller's simulation space. Consume or copy them during the callback. */
typedef void (*ClothDebugLine)(void *user, unsigned layer, const float a[3], const float b[3], const float rgb[3]);

void cloth_debug_mesh(const ClothMesh *mesh, const float positions[][3], const float *weights,
                      unsigned layers, ClothDebugLine emit, void *user);
void cloth_debug_reference(const ClothMesh *mesh, const float positions[][3], const ClothReference *ref,
                           const float *max_distance, const ClothBackstop *backstop, unsigned layers, ClothDebugLine emit,
                           void *user);
void cloth_debug_cone(const ClothSphere *a, const ClothSphere *b, ClothDebugLine emit, void *user);
void cloth_debug_bone(const float parent[3], const float joint[3], ClothDebugLine emit, void *user);

/* A negative weight_joint shows the max-distance map; other values are skeleton joint indices. */
bool garment_actor_debug_lines(const GarmentActor *actor, const nt_skeletal_skeleton_t *skel,
                               const nt_skeletal_mat34_t *pose, unsigned layers, int weight_joint,
                               ClothDebugLine emit, void *user);

#endif
