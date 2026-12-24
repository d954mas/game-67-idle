#include "stand_view_text.h"

#include <stdio.h>
#include <string.h>

#include "atlas/nt_atlas.h"
#include "color/nt_color.h"
#include "font/nt_font.h"
#include "fs/nt_fs.h"
#include "graphics/nt_gfx.h"
#include "hash/nt_hash.h"
#include "material/nt_material.h"
#include "material/nt_program_ref.h"
#include "math/nt_math.h"
#include "nt_pack_format.h"
#include "render/nt_render_defs.h"
#include "renderers/nt_sprite_renderer.h"
#include "renderers/nt_text_renderer.h"
#include "resource/nt_resource.h"
#include "body_sync_view_text.h" /* generated with the pack: its resource ids */

/* 60 % black: the scene stays readable behind the panel, the text in front of it. */
#define PANEL_COLOUR NT_RGBA8(0, 0, 0, 153)
#define TEXT_COLOUR NT_RGBA8(240, 244, 250, 255)
/* U+2026, packed with the font: one column, where "..." would take three. */
#define ELLIPSIS "\xE2\x80\xA6"

static struct {
    bool started;                                  /* everything below is up */
    bool fs, resource, material, font_module; /* the modules started so far */
    nt_hash32_t pack;
    nt_program_ref_t text_program, panel_program;
    nt_material_t text_material, panel_material;
    nt_font_t font;
    bool font_filled;
    nt_resource_t panel_atlas;
} s_text;

static nt_material_t blended(const char *label) {
    return nt_material_create(&(nt_material_create_desc_t){
        .blend = nt_blend_alpha_premultiplied(), .depth_test = false, .depth_write = false, .cull_mode = NT_CULL_NONE, .label = label});
}

bool stand_view_text_init(const char *pack_path) {
    memset(&s_text, 0, sizeof(s_text));
    /* Each module is marked as it starts, so a failure part way unwinds only what started. */
    if (!(s_text.fs = nt_fs_init() == NT_OK) || !(s_text.resource = nt_resource_init(&(nt_resource_desc_t){0}) == NT_OK)) {
        stand_view_text_shutdown();
        return false;
    }
    nt_resource_register_type(NT_ASSET_SHADER_CODE, &(nt_resource_type_desc_t){.activate = nt_gfx_activate_shader, .deactivate = nt_gfx_deactivate_shader});
    nt_resource_register_type(NT_ASSET_TEXTURE, &(nt_resource_type_desc_t){.activate = nt_gfx_activate_texture, .deactivate = nt_gfx_deactivate_texture});
    nt_atlas_init(1);
    nt_material_init(&(nt_material_desc_t){.max_materials = 2});
    s_text.material = true;
    nt_font_init(&(nt_font_desc_t){.max_fonts = 1});
    s_text.font_module = true;
    s_text.pack = nt_hash32_str("body_sync_stand_view");
    if (nt_resource_mount(s_text.pack, 100) != NT_OK || nt_resource_load_file(s_text.pack, pack_path) != NT_OK) {
        stand_view_text_shutdown();
        return false;
    }
    s_text.text_program.vs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_SLUG_TEXT_VERT, NT_ASSET_SHADER_CODE);
    s_text.text_program.fs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_SLUG_TEXT_FRAG, NT_ASSET_SHADER_CODE);
    s_text.text_program.label = "stand_view/text";
    s_text.panel_program.vs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_SPRITE_VERT, NT_ASSET_SHADER_CODE);
    s_text.panel_program.fs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_SPRITE_FRAG, NT_ASSET_SHADER_CODE);
    s_text.panel_program.label = "stand_view/panel";
    s_text.text_material = blended("stand_view/text");
    s_text.panel_material = blended("stand_view/panel");
    s_text.font = nt_font_create(&(nt_font_create_desc_t){.max_glyphs = 128, .measure_cache_size = 64});
    s_text.panel_atlas = nt_resource_request(ASSET_ATLAS_STAND_VIEW_PANEL, NT_ASSET_ATLAS);
    nt_resource_set_activate_time_budget(0);
    s_text.started = true;
    return true;
}

/* The engine's teardown order (as ui-kit's example): renderers, then the handles, then the
   modules; a resource step between releases the pins the destroys queued. */
void stand_view_text_shutdown(void) {
    if (s_text.started) {
        nt_sprite_renderer_shutdown();
        nt_text_renderer_shutdown();
        nt_font_destroy(s_text.font);
        nt_material_destroy(s_text.text_material);
        nt_material_destroy(s_text.panel_material);
        nt_program_ref_drop(&s_text.text_program);
        nt_program_ref_drop(&s_text.panel_program);
    }
    if (s_text.font_module) {
        nt_font_shutdown();
    }
    if (s_text.material) {
        nt_material_shutdown();
    }
    if (s_text.resource) {
        nt_resource_step();
        nt_resource_shutdown();
        nt_atlas_shutdown();
    }
    nt_hash_shutdown();
    if (s_text.fs) {
        nt_fs_shutdown();
    }
    memset(&s_text, 0, sizeof(s_text));
}

static bool material_ready(nt_material_t material) {
    const nt_material_info_t *info = nt_material_get_info(material);
    return info && nt_gfx_program_ready(info->program);
}

static bool ready(void) {
    return s_text.font_filled && nt_resource_is_ready(s_text.panel_atlas) && material_ready(s_text.text_material) &&
           material_ready(s_text.panel_material);
}

bool stand_view_text_step(void) {
    if (!s_text.started) {
        return false;
    }
    nt_resource_step();
    if (!s_text.font_filled && nt_resource_pack_state(s_text.pack) == NT_PACK_STATE_READY) {
        uint32_t size = 0;
        const uint8_t *bytes = nt_resource_entry_bytes(s_text.pack, ASSET_FONT_STAND_VIEW_MONO, &size);
        if (bytes != NULL) {
            nt_font_fill(s_text.font, bytes, size);
            s_text.font_filled = true;
        }
    }
    if (nt_program_ref_update(&s_text.text_program)) {
        nt_material_set_program(s_text.text_material, s_text.text_program.program);
    }
    if (nt_program_ref_update(&s_text.panel_program)) {
        nt_material_set_program(s_text.panel_material, s_text.panel_program.program);
    }
    nt_font_step();
    return ready();
}

void stand_view_text_draw(const char *text, uint32_t width, uint32_t height) {
    if (!s_text.started || !text || width == 0 || height == 0 || !ready()) {
        return;
    }
    /* About 46 lines fill the height: a 1080-pixel frame reads at 23 px, never below 13. */
    float size = (float)height / 46.0f;
    size = size < 13.0f ? 13.0f : size;
    float margin = size * 0.6f;
    /* The panel fits the widest line and the line count at the font's own line advance. */
    nt_font_metrics_t m = nt_font_get_metrics(s_text.font);
    float advance = m.units_per_em ? size * (float)m.line_height / (float)m.units_per_em : size * 1.2f;
    /* Nothing is drawn off-screen. The face is monospaced, so a line fits in whole columns: one
       too long ends in an ellipsis at the right edge, and past the bottom the last row that
       fits says how many more lines there are. */
    float column = nt_font_measure(s_text.font, "M", size, 0.0f).width;
    float cols_room = column > 0.0f ? ((float)width - 2.0f * margin) / column : 1.0f;
    uint32_t cols = cols_room >= 8.0f ? (uint32_t)cols_room : 8u;
    float rows_room = ((float)height - 2.0f * margin) / advance;
    uint32_t rows = rows_room >= 1.0f ? (uint32_t)rows_room : 1u;
    uint32_t lines = 0;
    for (const char *p = text; *p; p++) {
        lines += *p == '\n' || p[1] == '\0';
    }
    static char fitted[8192];
    size_t at = 0;
    const char *p = text;
    uint32_t shown = lines > rows ? rows - 1u : lines;
    char more[32];
    for (uint32_t k = 0; k <= shown && at + 64 < sizeof(fitted); k++) {
        const char *line = p;
        size_t n;
        if (k == shown) {
            if (lines <= rows) {
                break;
            }
            int m_len = snprintf(more, sizeof(more), "%s %u more", ELLIPSIS, lines - shown);
            line = more;
            n = m_len > 0 ? (size_t)m_len : 0;
        } else {
            const char *end = strchr(p, '\n');
            n = end ? (size_t)(end - p) : strlen(p);
            p = end ? end + 1 : p + n;
        }
        size_t room = sizeof(fitted) - at - 8;
        if (n > cols) {
            size_t keep = cols - 1u < room ? cols - 1u : room;
            memcpy(fitted + at, line, keep);
            at += keep;
            memcpy(fitted + at, ELLIPSIS, sizeof(ELLIPSIS) - 1);
            at += sizeof(ELLIPSIS) - 1;
        } else {
            size_t keep = n < room ? n : room;
            memcpy(fitted + at, line, keep);
            at += keep;
        }
        fitted[at++] = '\n';
    }
    fitted[at] = '\0';
    text = fitted;
    float text_w = 0.0f, text_h = 0.0f;
    for (const char *line = text; *line;) {
        const char *end = strchr(line, '\n');
        size_t n = end ? (size_t)(end - line) : strlen(line);
        nt_text_size_t one = nt_font_measure_n(s_text.font, line, n, size, 0.0f);
        text_w = one.width > text_w ? one.width : text_w;
        text_h += advance;
        line = end ? end + 1 : line + n;
    }
    float w = (float)width, h = (float)height;

    mat4 projection, identity, model;
    glm_ortho(0.0f, w, 0.0f, h, -1.0f, 1.0f, projection);
    glm_mat4_identity(identity);
    nt_frame_uniforms_t uniforms = {0};
    memcpy(uniforms.view_proj, projection, sizeof(uniforms.view_proj));
    memcpy(uniforms.view, identity, sizeof(uniforms.view));
    memcpy(uniforms.proj, projection, sizeof(uniforms.proj));
    uniforms.resolution[0] = w;
    uniforms.resolution[1] = h;
    uniforms.resolution[2] = 1.0f / w;
    uniforms.resolution[3] = 1.0f / h;
    uniforms.near_far[0] = -1.0f;
    uniforms.near_far[1] = 1.0f;
    nt_gfx_bind_uniform_block(NT_GFX_SLOT_GLOBALS, &uniforms, sizeof(uniforms));

    /* The white pixel is one unit at one pixel per unit: the model's scale is the panel's size. */
    float panel_w = text_w + margin, panel_h = text_h + margin;
    glm_mat4_identity(model);
    glm_translate(model, (vec3){margin * 0.5f, h - margin * 0.5f - panel_h, 0.0f});
    glm_scale(model, (vec3){panel_w, panel_h, 1.0f});
    nt_sprite_renderer_set_material(s_text.panel_material);
    nt_sprite_renderer_emit_region(nt_atlas_ref_resolve(nt_atlas_ref(s_text.panel_atlas, ASSET_ATLAS_REGION_STAND_VIEW_PANEL__WHITE.value)), (const float *)model, 0.0f, 0.0f, PANEL_COLOUR, 0, NULL, 0);

    glm_mat4_identity(model);
    glm_translate(model, (vec3){margin, h - margin - size, 0.0f});
    nt_text_renderer_set_material(s_text.text_material);
    nt_text_style_t style = {.font = s_text.font, .size = size, .color = TEXT_COLOUR};
    nt_text_renderer_draw(&style, (const float *)model, text);
}
