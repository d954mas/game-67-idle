#ifndef GARMENT_PROBE_H
#define GARMENT_PROBE_H

#include "cJSON.h"
#include "garment/actor.h"

/* Serializes GarmentStats into a DevAPI JSON object under the standard field names. */
static inline void garment_probe_json(cJSON *out, const GarmentStats *stats) {
    cJSON_AddStringToObject(out, "id", stats->id ? stats->id : "");
    cJSON_AddBoolToObject(out, "ready", stats->ready);
    cJSON_AddBoolToObject(out, "finite", stats->finite);
    cJSON_AddNumberToObject(out, "pieces", stats->pieces);
    cJSON_AddNumberToObject(out, "vertices", stats->vertices);
    cJSON_AddNumberToObject(out, "surface_faces", stats->surface_faces);
    cJSON_AddNumberToObject(out, "render_vertices", stats->render_vertices);
    cJSON_AddNumberToObject(out, "missing_bindings", stats->missing_bindings);
    cJSON_AddNumberToObject(out, "steps", stats->steps);
    cJSON_AddNumberToObject(out, "max_displacement_m", (double)stats->max_displacement_m);
    cJSON_AddNumberToObject(out, "max_strain", (double)stats->max_strain);
    cJSON_AddNumberToObject(out, "max_distance_excess_m", (double)stats->max_distance_excess_m);
    cJSON_AddNumberToObject(out, "backstop_depth_m", (double)stats->backstop_depth_m);
    cJSON_AddNumberToObject(out, "held_vertices", stats->held_vertices);
    cJSON_AddNumberToObject(out, "held_depth_m", (double)stats->held_depth_m);
}

#endif
