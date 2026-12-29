#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "graphics/nt_gfx.h"

typedef struct {
    uint32_t version, width, height, fps, sample_rate;
    uint32_t count, cut_in, cut_out, marker; /* UINT32_MAX for a take without an accent. */
} nc_shot;

typedef struct {
    nt_render_target_t target;
    uint32_t index;
    uint32_t fps;
    bool accent;
    bool present;
} nc_frame;

typedef enum { NC_PREVIEW, NC_EXPORT, NC_DELAYED } nc_mode;
/* Draw to frame.target and return the four calibration channels for the frame log. */
typedef bool (*nc_draw)(nc_frame frame, float state[4]);
/* Run in a fresh directory. A failed take may contain incomplete files. */
bool nc_run(const nc_shot *shot, nc_mode mode, nc_draw draw);
