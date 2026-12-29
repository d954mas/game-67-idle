#include "capture.h"
#include "graphics/nt_gfx.h"
#include "time/nt_time.h"
#include "window/nt_window.h"
#include <stdio.h>
#include <stdlib.h>

bool nc_run(const nc_shot *s, nc_mode mode, nc_draw draw) {
    if (!s || !draw || s->version != 1 || !s->fps || !s->sample_rate || s->sample_rate % s->fps ||
        s->cut_in >= s->cut_out || s->cut_out > s->count ||
        (s->marker != UINT32_MAX && (s->cut_in > s->marker || s->marker >= s->cut_out)) ||
        !s->width || !s->height || s->width > UINT16_MAX || s->height > UINT16_MAX ||
        s->width > UINT32_MAX / 4U / s->height) {
        return false;
    }
    const uint32_t bytes = s->width * s->height * 4U;
    const uint32_t start = mode == NC_PREVIEW ? s->cut_in : 0;
    const uint32_t end = mode == NC_PREVIEW ? s->cut_out : s->count;
    uint8_t *pixels = malloc(bytes);
    uint8_t *screen = mode == NC_PREVIEW ? malloc(bytes) : NULL;
    FILE *raw = NULL;
    FILE *log = NULL;
    if (fopen_s(&raw, "take.rgba", "wbx") || fopen_s(&log, "frames.csv", "wx")) {
        fprintf(stderr,"Cannot create a new take. Use an empty writable directory.\n");
    }
    bool ok = raw && log && pixels && (mode != NC_PREVIEW || screen);
    nt_render_target_t target = NT_RENDER_TARGET_INVALID;
    nt_texture_t color = {0};
    if (ok) {
        color = nt_gfx_make_texture(&(nt_texture_desc_t){
            .width=(uint16_t)s->width,.height=(uint16_t)s->height,
            .format=NT_TEXTURE_FORMAT_RGBA8,.min_filter=NT_FILTER_NEAREST,.mag_filter=NT_FILTER_NEAREST,.label="film"});
        if (color.id) target = nt_gfx_make_render_target(&(nt_render_target_desc_t){.color=color,.label="film"});
        ok = target.id != 0;
    }
    for (uint32_t i = start; ok && i < end; ++i) {
        double before = nt_time_now();
        if (mode == NC_DELAYED) {
            nt_time_sleep(0.001 * (double)((i * 37U) % 53U));
        }
        nt_window_poll();
        if (nt_window_should_close()) {
            ok = false;
            break;
        }
        if (mode == NC_PREVIEW && (g_nt_window.fb_width != s->width || g_nt_window.fb_height != s->height)) {
            fprintf(stderr, "Framebuffer size changed to %u x %u\n", g_nt_window.fb_width, g_nt_window.fb_height);
            ok = false;
            break;
        }
        nt_gfx_begin_frame(g_nt_window.fb_width, g_nt_window.fb_height);
        float state[4] = {0};
        nc_frame frame = {.target=target, .index = i, .fps = s->fps, .accent = i == s->marker, .present=mode==NC_PREVIEW};
        ok = draw(frame, state);
        nt_gfx_end_frame();
        if (!ok || !nt_gfx_read_pixels(target, 0, 0, (int)s->width, (int)s->height, pixels, bytes)) {
            ok = false;
            break;
        }
        if (screen) {
            if (!nt_gfx_read_pixels(NT_RENDER_TARGET_INVALID,0,0,(int)s->width,(int)s->height,screen,bytes)) {
                ok = false;
                break;
            }
            for (uint32_t j=0; j<bytes; ++j) {
                if (j%4U != 3U && abs((int)screen[j]-(int)pixels[j]) > 1) {
                    fprintf(stderr,"Preview mismatch at frame %u, byte %u: %u vs %u\n",i,j,(unsigned)screen[j],(unsigned)pixels[j]);
                    ok = false;
                    break;
                }
            }
            if (!ok) break;
        }
        const uint64_t sample = (uint64_t)(i - start) * (s->sample_rate / s->fps);
        ok = fwrite(pixels, 1, bytes, raw) == bytes &&
             fprintf(log, "%u,%llu,%d,%a,%a,%a,%a\n", i, (unsigned long long)sample, (int)frame.accent,
                     (double)state[0], (double)state[1], (double)state[2], (double)state[3]) > 0;
        if (mode == NC_PREVIEW) {
            nt_window_swap_buffers();
            double wait = 1.0 / s->fps - (nt_time_now() - before);
            if (wait > 0) nt_time_sleep(wait);
        }
    }
    if (color.id) nt_gfx_destroy_texture(color);
    if (raw && fclose(raw)) ok = false;
    if (log && fclose(log)) ok = false;
    free(pixels);
    free(screen);
    return ok;
}
