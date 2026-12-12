/* UI Lab: the studio UI kit in the real renderer. Seven scenes, five themes, a
 * command line that can open any of them at any window size, drive a scripted
 * pointer through them and write the framebuffer out, so a review is a set of
 * frames rather than a description. */
#include "app/nt_app.h"
#include "atlas/nt_atlas.h"
#include "core/nt_core.h"
#include "font/nt_font.h"
#include "fs/nt_fs.h"
#include "graphics/nt_gfx.h"
#include "hash/nt_hash.h"
#include "http/nt_http.h"
#include "input/nt_input.h"
#include "log/nt_log.h"
#include "material/nt_material.h"
#include "material/nt_program_ref.h"
#include "memory/nt_mem_scratch.h"
#include "nt_pack_format.h"
#include "renderers/nt_sprite_renderer.h"
#include "renderers/nt_text_renderer.h"
#include "resource/nt_resource.h"
#include "ui/nt_ui.h"
#include "ui/nt_ui_modal.h"
#include "window/nt_window.h"

#include "features/ui_kit/ui_shape.h"
#include "features/ui_kit/ui_theme.h"

#include "lab.h"
#include "lab_theme.h"
#include "lab_ui_runtime.h"
#include "ui_lab.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef NT_PLATFORM_WEB
#include "platform/web/nt_platform_web.h"
#endif

#define SCRATCH_ARENA_SIZE ((size_t)512U * 1024U)
_Alignas(max_align_t) static uint8_t s_scratch_mem[SCRATCH_ARENA_SIZE];
// Quads and glyphs per frame: vertex = quads x 4 x (20 B sprite + 64 B custom attrs) + glyphs x 4 x 48 B; index = (quads + glyphs) x 6 x 4 B.
#define FRAME_QUADS 4096U
#define FRAME_VERTEX_BYTES (FRAME_QUADS * 4U * (84U + 48U))
#define FRAME_INDEX_BYTES (FRAME_QUADS * 2U * 6U * 4U)
#define TAP_MAX 8
// A scripted tap lands after the first frames settled and the next one waits
// for the previous press to be handled and animated.
#define TAP_FIRST 20
#define TAP_PERIOD 15
#define SHOT_SETTLE 30
// A broken pack (bad shaders, no atlas region) can leave the UI runtime
// gated forever; without a cap the process hangs instead of failing.
#define READY_WATCHDOG_FRAMES 600

static struct {
    const char *scene;
    const char *theme;
    const char *shot;
    int width;
    int height;
    int frames;
    int tap_count;
    float taps[TAP_MAX][2];
    bool hover;
    float hover_x;
    float hover_y;
    float wheel; // notches delivered once at the hover point, before any tap
} s_cli = {.width = 1280, .height = 800};

static nt_program_ref_t s_sprite_program;
static nt_program_ref_t s_text_program;
static nt_program_ref_t s_radial_program;
static nt_material_t s_sprite_material;
static nt_material_t s_text_material;
static nt_material_t s_radial_material;
static nt_resource_t s_atlas;
static bool s_font_filled;
static nt_font_t s_font;
static nt_hash32_t s_pack_id;
static uint32_t s_ready_frames;
static uint32_t s_total_frames; // frames spent waiting on the ready gate
static bool s_regions_checked;
static bool s_regions_warned;
static int s_exit_code; // set by a frame-loop failure; nt_app_quit() alone cannot carry one

// Mirrors lab_theme.c's THEMES[] and lab.c's SCENES[] ids. Kept as a literal
// copy (like this file's own usage() string already was) so an unknown id is
// rejected before nt_engine_init, rather than after a window/GL/pack is open.
static const char *const LAB_THEME_IDS[] = {"b", "forest", "ember", "night", "shape"};
static const char *const LAB_SCENE_IDS[] = {"hud", "upgrade", "result", "settings", "components", "themes", "looks", "ads"};

static bool id_known(const char *id, const char *const *ids, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(ids[i], id) == 0) {
            return true;
        }
    }
    return false;
}

static void usage(void) {
    (void)printf("Exit codes: 0 ok, 2 usage, 3 runtime failure.\n"
                 "ui_lab [--scene hud|upgrade|result|settings|components|themes|looks] [--theme b|forest|ember|night|shape]\n"
                 "       [--size WxH] [--frames N] [--shot file.ppm] [--tap X,Y]... [--hover X,Y] [--wheel N]\n"
                 "Keys: 1-7 scenes, T next theme, Esc closes a sheet or returns to the HUD.\n");
}

static bool parse_pair(const char *text, char sep, float *a, float *b) {
    char *end = NULL;
    *a = strtof(text, &end);
    if (end == text || *end != sep) {
        return false;
    }
    const char *rest = end + 1;
    *b = strtof(rest, &end);
    return end != rest;
}

static bool parse_args(int argc, char *argv[]) {
    // Every option takes one value, so the cursor moves two at a time.
    for (int i = 1; i < argc; i += 2) {
        const char *arg = argv[i];
        const char *value = (i + 1 < argc) ? argv[i + 1] : NULL;
        if (strcmp(arg, "--help") == 0) {
            usage();
            return false;
        }
        if (value == NULL) {
            (void)fprintf(stderr, "%s needs a value\n", arg);
            return false;
        }
        if (strcmp(arg, "--scene") == 0) {
            s_cli.scene = value;
        } else if (strcmp(arg, "--theme") == 0) {
            s_cli.theme = value;
        } else if (strcmp(arg, "--shot") == 0) {
            s_cli.shot = value;
        } else if (strcmp(arg, "--frames") == 0) {
            s_cli.frames = atoi(value);
        } else if (strcmp(arg, "--size") == 0) {
            float w = 0.0F;
            float h = 0.0F;
            if (!parse_pair(value, 'x', &w, &h) || w < 64.0F || h < 64.0F) {
                (void)fprintf(stderr, "--size wants WxH\n");
                return false;
            }
            s_cli.width = (int)w;
            s_cli.height = (int)h;
        } else if (strcmp(arg, "--tap") == 0) {
            if (s_cli.tap_count >= TAP_MAX || !parse_pair(value, ',', &s_cli.taps[s_cli.tap_count][0], &s_cli.taps[s_cli.tap_count][1])) {
                (void)fprintf(stderr, "--tap wants X,Y (at most %d taps)\n", TAP_MAX);
                return false;
            }
            s_cli.tap_count++;
        } else if (strcmp(arg, "--wheel") == 0) {
            s_cli.wheel = strtof(value, NULL);
        } else if (strcmp(arg, "--hover") == 0) {
            if (!parse_pair(value, ',', &s_cli.hover_x, &s_cli.hover_y)) {
                (void)fprintf(stderr, "--hover wants X,Y\n");
                return false;
            }
            s_cli.hover = true;
        } else {
            (void)fprintf(stderr, "unknown option %s\n", arg);
            usage();
            return false;
        }
    }
    if (s_cli.wheel != 0.0F && !s_cli.hover) {
        (void)fprintf(stderr, "--wheel needs --hover: a wheel notch is delivered at the hover point\n");
        return false;
    }
    return true;
}

// The pack sits beside the executable, which is how bin/assets is laid out.
static void pack_path(char *out, size_t cap) {
    const char *dir_end = NULL;
#ifdef _WIN32
    char *exe = NULL;
    if (_get_pgmptr(&exe) == 0 && exe != NULL) {
        const char *a = strrchr(exe, '\\');
        const char *b = strrchr(exe, '/');
        dir_end = a > b ? a : b;
        if (dir_end != NULL) {
            (void)snprintf(out, cap, "%.*s/%s", (int)(dir_end - exe), exe, UI_LAB_PACK_PATH);
            return;
        }
    }
#endif
    (void)dir_end;
    (void)snprintf(out, cap, "%s", UI_LAB_PACK_PATH);
}

static void link_programs(void) {
    if (nt_program_ref_update(&s_sprite_program)) {
        nt_material_set_program(s_sprite_material, s_sprite_program.program);
    }
    if (nt_program_ref_update(&s_text_program)) {
        nt_material_set_program(s_text_material, s_text_program.program);
    }
    if (nt_program_ref_update(&s_radial_program)) {
        nt_material_set_program(s_radial_material, s_radial_program.program);
    }
}

// The scripted pointer: a hover held from the first frame, and taps that
// press, hold and release on three consecutive frames each.
static void scripted_pointer(nt_pointer_t *p) {
    memset(p, 0, sizeof *p);
    p->type = NT_POINTER_MOUSE;
    if (s_cli.hover) {
        p->active = true;
        p->x = s_cli.hover_x;
        p->y = s_cli.hover_y;
        if (s_cli.wheel != 0.0F && s_ready_frames == TAP_FIRST / 2) {
            p->wheel_dy = s_cli.wheel;
        }
    }
    for (int i = 0; i < s_cli.tap_count; ++i) {
        const int phase = (int)s_ready_frames - (TAP_FIRST + i * TAP_PERIOD);
        if (phase < 0 || phase > 2) {
            continue;
        }
        p->active = true;
        p->x = s_cli.taps[i][0];
        p->y = s_cli.taps[i][1];
        if (phase == 0) {
            p->buttons[NT_BUTTON_LEFT].is_pressed = true;
            p->buttons[NT_BUTTON_LEFT].is_down = true;
        } else if (phase == 1) {
            p->buttons[NT_BUTTON_LEFT].is_down = true;
        } else {
            p->buttons[NT_BUTTON_LEFT].is_released = true;
        }
    }
}

static bool scripted(void) { return s_cli.hover || s_cli.tap_count > 0; }

static uint32_t shot_frame(void) {
    uint32_t frame = (uint32_t)(s_cli.frames > 0 ? s_cli.frames : 60);
    if (s_cli.tap_count > 0) {
        const uint32_t after_taps = (uint32_t)(TAP_FIRST + s_cli.tap_count * TAP_PERIOD + SHOT_SETTLE);
        frame = frame > after_taps ? frame : after_taps;
    }
    return frame;
}

// Binary PPM: no dependency, and the lab tool turns it into PNG.
static bool write_ppm(const char *path) {
    const int w = (int)g_nt_window.fb_width;
    const int h = (int)g_nt_window.fb_height;
    if (w <= 0 || h <= 0) {
        return false;
    }
    const size_t count = (size_t)w * (size_t)h;
    uint8_t *rgba = (uint8_t *)malloc(count * 4U);
    uint8_t *rgb = (uint8_t *)malloc(count * 3U);
    bool ok = rgba != NULL && rgb != NULL && nt_gfx_read_pixels(NT_RENDER_TARGET_INVALID, 0, 0, w, h, rgba, (uint32_t)(count * 4U));
    if (ok) {
        for (size_t i = 0; i < count; ++i) {
            rgb[i * 3U] = rgba[i * 4U];
            rgb[i * 3U + 1U] = rgba[i * 4U + 1U];
            rgb[i * 3U + 2U] = rgba[i * 4U + 2U];
        }
        FILE *f = fopen(path, "wb");
        ok = f != NULL;
        if (ok) {
            (void)fprintf(f, "P6\n%d %d\n255\n", w, h);
            ok = fwrite(rgb, 1, count * 3U, f) == count * 3U;
            (void)fclose(f);
        }
    }
    free(rgba);
    free(rgb);
    if (ok) {
        nt_log_info("ui_lab: wrote %s (%dx%d)", path, w, h);
    } else {
        nt_log_error("ui_lab: could not write %s", path);
    }
    return ok;
}

static void handle_keys(nt_ui_context_t *ctx) {
    // An open sheet or list, or a focused field, owns the keys.
    if (nt_ui_wants_keyboard(ctx)) {
        return;
    }
    static const nt_key_t SCENE_KEYS[LAB_SCENE_COUNT] = {NT_KEY_1, NT_KEY_2, NT_KEY_3, NT_KEY_4, NT_KEY_5, NT_KEY_6, NT_KEY_7};
    for (int i = 0; i < LAB_SCENE_COUNT; ++i) {
        if (nt_input_key_is_pressed(SCENE_KEYS[i])) {
            lab_goto((lab_scene_id_t)i);
        }
    }
    if (nt_input_key_is_pressed(NT_KEY_T)) {
        lab_request_theme((lab_theme_index() + 1) % lab_theme_count());
    }
    if (nt_input_key_is_pressed(NT_KEY_ESCAPE) && lab_scene() != LAB_SCENE_HUD) {
        lab_goto(LAB_SCENE_HUD);
    }
}

static void frame(void) {
    nt_window_poll();
    nt_gfx_begin_frame(g_nt_window.fb_width, g_nt_window.fb_height);
    if (g_nt_gfx.context_restored) {
        nt_resource_invalidate(NT_ASSET_TEXTURE);
        nt_program_ref_drop(&s_sprite_program);
        nt_program_ref_drop(&s_text_program);
        nt_program_ref_drop(&s_radial_program);
        nt_resource_invalidate(NT_ASSET_SHADER_CODE);
        lab_ui_runtime_restore_gpu();
    }
    nt_input_poll();
    nt_arena_reset(&g_nt_mem_scratch);

    nt_ui_context_t *ctx = lab_ui_runtime_ctx();

    nt_resource_step();
    link_programs();
    if (!s_font_filled && nt_resource_pack_state(s_pack_id) == NT_PACK_STATE_READY) {
        uint32_t size = 0;
        const uint8_t *bytes = nt_resource_entry_bytes(s_pack_id, ASSET_FONT_UI_LAB_FONT, &size);
        NT_ASSERT(bytes != NULL && "ui_lab: the pack carries no font");
        nt_font_fill(s_font, bytes, size);
        s_font_filled = true;
    }
    nt_font_step();


    const ui_tokens_t *t = ui_theme_tokens();
    nt_gfx_begin_pass(&(nt_pass_desc_t){
        .clear_color = {(float)(t->shell & 0xFFU) / 255.0F, (float)((t->shell >> 8) & 0xFFU) / 255.0F,
                        (float)((t->shell >> 16) & 0xFFU) / 255.0F, 1.0F},
        .clear_depth = 1.0F,
    });

    bool drew = false;
    if (lab_ui_runtime_ready()) {
        if (!s_regions_checked) {
            if (lab_theme_regions_ready()) {
                s_regions_checked = true;
            } else if (!s_regions_warned) {
                nt_log_error("ui_lab: theme regions not ready yet");
                s_regions_warned = true;
            }
        }
        lab_update(ctx, g_nt_app.dt);
        nt_pointer_t pointers[NT_INPUT_MAX_POINTERS];
        if (scripted()) {
            memset(pointers, 0, sizeof pointers);
            scripted_pointer(&pointers[0]);
        } else {
            memcpy(pointers, g_nt_input.pointers, sizeof pointers);
        }
        if (lab_ui_runtime_begin(g_nt_app.dt, pointers, NT_INPUT_MAX_POINTERS, scripted() ? 0U : g_nt_input.primary)) {
            handle_keys(ctx);
            lab_build(ctx);
            lab_ui_runtime_end();
            drew = true;
        }
    }
    nt_gfx_end_pass();
    nt_gfx_end_frame();

    if (drew) {
        s_ready_frames++;
        const bool capture = s_cli.shot != NULL && s_ready_frames == shot_frame();
        const bool done = s_cli.shot == NULL && s_cli.frames > 0 && s_ready_frames >= (uint32_t)s_cli.frames;
        if (capture) {
            // Never write a capture over regions that failed to load: a blank
            // or garbage frame must not read back as success.
            if (!s_regions_checked) {
                nt_log_error("ui_lab: capture requested before theme regions were ready");
                s_exit_code = 3;
            } else if (!write_ppm(s_cli.shot)) {
                s_exit_code = 3;
            }
        }
        if (capture || done) {
            nt_app_quit();
        }
    } else if (s_ready_frames == 0 && ++s_total_frames >= READY_WATCHDOG_FRAMES) {
        nt_log_error("ui_lab: pack never became ready");
        s_exit_code = 3;
        nt_app_quit();
    }
    nt_window_swap_buffers();
}

int main(int argc, char *argv[]) {
    if (!parse_args(argc, argv)) {
        return 2;
    }
    // Validated here, against the id tables above, before any window, GL
    // context or pack is opened: a bad id must not leave one of those behind.
    if (s_cli.theme != NULL && !id_known(s_cli.theme, LAB_THEME_IDS, sizeof LAB_THEME_IDS / sizeof LAB_THEME_IDS[0])) {
        (void)fprintf(stderr, "unknown theme %s\n", s_cli.theme);
        return 2;
    }
    if (s_cli.scene != NULL && !id_known(s_cli.scene, LAB_SCENE_IDS, sizeof LAB_SCENE_IDS / sizeof LAB_SCENE_IDS[0])) {
        (void)fprintf(stderr, "unknown scene %s\n", s_cli.scene);
        return 2;
    }

    nt_engine_config_t config = {0};
    config.app_name = "ui_lab";
    if (nt_engine_init(&config) != NT_OK) {
        return 1;
    }

    g_nt_window.title = "UI Lab";
    g_nt_window.width = (uint32_t)s_cli.width;
    g_nt_window.height = (uint32_t)s_cli.height;
    nt_window_init();
    nt_input_init();

    nt_gfx_desc_t gfx_desc = nt_gfx_desc_defaults();
    gfx_desc.frame_capacity[NT_GFX_FRAME_VERTEX] = FRAME_VERTEX_BYTES;
    gfx_desc.frame_capacity[NT_GFX_FRAME_INDEX] = FRAME_INDEX_BYTES;
    gfx_desc.frame_capacity[NT_GFX_FRAME_UNIFORM] = 512U; // one 256 B view block plus offset alignment up to 256
    nt_gfx_init(&gfx_desc);

    nt_http_init();
    nt_fs_init();
    nt_resource_init(&(nt_resource_desc_t){0});
    nt_arena_init(&g_nt_mem_scratch, s_scratch_mem, sizeof s_scratch_mem);
    nt_resource_register_type(NT_ASSET_TEXTURE, &(nt_resource_type_desc_t){.activate = nt_gfx_activate_texture, .deactivate = nt_gfx_deactivate_texture});
    nt_resource_register_type(NT_ASSET_SHADER_CODE, &(nt_resource_type_desc_t){.activate = nt_gfx_activate_shader, .deactivate = nt_gfx_deactivate_shader});
    nt_atlas_init();
    nt_material_init(&(nt_material_desc_t){.max_materials = 4});
    nt_font_init(&(nt_font_desc_t){.max_fonts = 1});

    s_pack_id = nt_hash32_str("ui_lab");
    nt_resource_mount(s_pack_id, 100);
    char path[1024];
    pack_path(path, sizeof path);
    if (nt_resource_load_auto(s_pack_id, path) != NT_OK) {
        (void)fprintf(stderr, "ui_lab: failed to load pack %s\n", path);
        return 3;
    }

    // The kit's uber program draws every plain sprite as sprite.frag does and
    // the kit's SDF shapes in the same batch, so it is the base material.
    s_sprite_program.vs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_UI_UBER_VERT, NT_ASSET_SHADER_CODE);
    s_sprite_program.fs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_UI_UBER_FRAG, NT_ASSET_SHADER_CODE);
    s_text_program.vs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_SLUG_TEXT_VERT, NT_ASSET_SHADER_CODE);
    s_text_program.fs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_SLUG_TEXT_FRAG, NT_ASSET_SHADER_CODE);
    s_radial_program.vs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_SPRITE_RADIAL_VERT, NT_ASSET_SHADER_CODE);
    s_radial_program.fs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_RADIAL_FRAG, NT_ASSET_SHADER_CODE);
    s_atlas = nt_resource_request(ASSET_ATLAS_UI, NT_ASSET_ATLAS);

    // Premultiplied atlas and premultiplied text output: the kit's alpha contract.
    // The sprite renderer binds the atlas page as u_texture on every draw.
    const nt_material_create_desc_t uber = ui_kit_uber_material_desc();
    s_sprite_material = nt_material_create(&uber);
    s_text_material = nt_material_create(&(nt_material_create_desc_t){
        .blend = nt_blend_alpha_premultiplied(),
        .depth_test = false,
        .depth_write = false,
        .cull_mode = NT_CULL_NONE,
        .label = "ui_lab_text",
    });
    // The radial SDF: the extended sprite layout the kit draws its discs with.
    s_radial_material = nt_material_create(&(nt_material_create_desc_t){
        .blend = nt_blend_alpha_premultiplied(),
        .depth_test = false,
        .depth_write = false,
        .cull_mode = NT_CULL_NONE,
        .attr_map[0] = {.stream_name = "a_radial", .location = 4},
        .attr_map[1] = {.stream_name = "a_layout", .location = 7},
        .attr_map_count = 2,
        .label = "ui_lab_radial",
    });
    s_font = nt_font_create(&(nt_font_create_desc_t){
        .max_glyphs = 256,
        .measure_cache_size = 256,
    });
    nt_resource_set_activate_time_budget(0);

    lab_ui_runtime_init(s_sprite_material, s_text_material, s_font, &s_font_filled, s_atlas);
    ui_kit_shape_bind(s_sprite_material, s_atlas);
    lab_theme_bind(s_atlas, s_radial_material);
    lab_init();
    // The id itself was already validated pre-init; a failure here means the
    // live theme/scene table disagrees with LAB_THEME_IDS/LAB_SCENE_IDS above.
    if (s_cli.theme != NULL && !lab_theme_apply_id(s_cli.theme)) {
        nt_log_error("ui_lab: theme %s passed CLI validation but lab_theme_apply_id rejected it", s_cli.theme);
        return 3;
    }
    if (s_cli.scene != NULL && !lab_goto_id(s_cli.scene)) {
        nt_log_error("ui_lab: scene %s passed CLI validation but lab_goto_id rejected it", s_cli.scene);
        return 3;
    }

    g_nt_app.target_dt = 0.0F;
#ifdef NT_PLATFORM_WEB
    nt_platform_web_loading_complete();
#endif
    nt_log_info("ui_lab: %s build (%s)", nt_engine_build_string(), nt_engine_preset_string());
    nt_app_run(frame);

#ifndef NT_PLATFORM_WEB
    lab_ui_runtime_shutdown();
    nt_text_renderer_shutdown();
    nt_sprite_renderer_shutdown();
    nt_font_destroy(s_font);
    nt_font_shutdown();
    nt_material_destroy(s_sprite_material);
    nt_material_destroy(s_text_material);
    nt_material_destroy(s_radial_material);
    nt_program_ref_drop(&s_sprite_program);
    nt_program_ref_drop(&s_text_program);
    nt_program_ref_drop(&s_radial_program);
    nt_material_shutdown();
    // Releases the pins the destroys above queued, so the pack unmounts clean.
    nt_resource_step();
    nt_resource_shutdown();
    nt_fs_shutdown();
    nt_http_shutdown();
    nt_hash_shutdown();
    nt_gfx_shutdown();
    nt_input_shutdown();
    nt_window_shutdown();
    nt_engine_shutdown();
#endif
    return s_exit_code;
}
