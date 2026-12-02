#include "stand_view_text.h"

#include <string.h>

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
#include "renderers/nt_text_renderer.h"
#include "resource/nt_resource.h"
#include "body_sync_view_text.h" /* generated with the pack: its resource ids */

static struct {
    bool started;
    nt_hash32_t pack;
    nt_program_ref_t program;
    nt_material_t material;
    nt_font_t font;
    nt_resource_t font_resource;
} s_text;

bool stand_view_text_init(const char *pack_path) {
    memset(&s_text, 0, sizeof(s_text));
    if (nt_fs_init() != NT_OK || nt_hash_init(&(nt_hash_desc_t){0}) != NT_OK || nt_resource_init(&(nt_resource_desc_t){0}) != NT_OK) {
        return false;
    }
    s_text.started = true;
    nt_resource_register_type(NT_ASSET_SHADER_CODE, &(nt_resource_type_desc_t){.activate = nt_gfx_activate_shader, .deactivate = nt_gfx_deactivate_shader});
    nt_material_init(&(nt_material_desc_t){.max_materials = 2});
    nt_font_init(&(nt_font_desc_t){.max_fonts = 1});
    s_text.pack = nt_hash32_str("body_sync_stand_view");
    if (nt_resource_mount(s_text.pack, 100) != NT_OK || nt_resource_load_file(s_text.pack, pack_path) != NT_OK) {
        return false;
    }
    s_text.program.vs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_SLUG_TEXT_VERT, NT_ASSET_SHADER_CODE);
    s_text.program.fs = nt_resource_request(ASSET_SHADER_ASSETS_SHADERS_SLUG_TEXT_FRAG, NT_ASSET_SHADER_CODE);
    s_text.program.label = "stand_view/text";
    s_text.material = nt_material_create(&(nt_material_create_desc_t){
        .blend = nt_blend_alpha_premultiplied(), .depth_test = false, .depth_write = false, .cull_mode = NT_CULL_NONE, .label = "stand_view/text"});
    s_text.font = nt_font_create(&(nt_font_create_desc_t){.max_glyphs = 128, .measure_cache_size = 64});
    s_text.font_resource = nt_resource_request(ASSET_FONT_STAND_VIEW_MONO, NT_ASSET_FONT);
    nt_font_add(s_text.font, s_text.font_resource);
    nt_resource_set_activate_time_budget(0);
    return true;
}

void stand_view_text_shutdown(void) {
    if (!s_text.started) {
        return;
    }
    nt_text_renderer_shutdown();
    nt_font_shutdown();
    nt_material_shutdown();
    if (s_text.program.program.id != 0) {
        nt_gfx_destroy_program(s_text.program.program);
    }
    nt_resource_shutdown();
    nt_hash_shutdown();
    nt_fs_shutdown();
    s_text.started = false;
}

bool stand_view_text_step(void) {
    if (!s_text.started) {
        return false;
    }
    nt_resource_step();
    if (nt_program_ref_update(&s_text.program)) {
        nt_material_set_program(s_text.material, s_text.program.program);
    }
    nt_font_step();
    const nt_material_info_t *info = nt_material_get_info(s_text.material);
    return nt_resource_is_ready(s_text.font_resource) && info && nt_gfx_program_ready(info->program);
}

void stand_view_text_draw(const char *text, uint32_t width, uint32_t height, void (*panel)(float x, float y, float w, float h, void *ctx),
                          void *ctx) {
    if (!s_text.started || !text || width == 0 || height == 0) {
        return;
    }
    const nt_material_info_t *info = nt_material_get_info(s_text.material);
    if (!info || !nt_gfx_program_ready(info->program) || !nt_resource_is_ready(s_text.font_resource)) {
        return;
    }
    /* About 46 lines fill the height: a 1080-pixel frame reads at 23 px, never below 13. */
    float size = (float)height / 46.0f;
    size = size < 13.0f ? 13.0f : size;
    float margin = size * 0.6f;
    /* The panel fits the widest line and the line count at the font's own line advance. */
    nt_font_metrics_t m = nt_font_get_metrics(s_text.font);
    float advance = m.units_per_em ? size * (float)m.line_height / (float)m.units_per_em : size * 1.2f;
    nt_text_size_t box = {0};
    for (const char *line = text; *line;) {
        const char *end = strchr(line, '\n');
        size_t n = end ? (size_t)(end - line) : strlen(line);
        nt_text_size_t one = nt_font_measure_n(s_text.font, line, n, size, 0.0f);
        box.width = one.width > box.width ? one.width : box.width;
        box.height += advance;
        line = end ? end + 1 : line + n;
    }
    float w = (float)width, h = (float)height;
    if (panel) {
        panel(margin * 0.5f, h - margin * 1.5f - box.height, box.width + margin, box.height + margin, ctx);
    }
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
    glm_mat4_identity(model);
    glm_translate(model, (vec3){margin, h - margin - size, 0.0f});
    nt_text_renderer_set_material(s_text.material);
    nt_text_style_t style = {.font = s_text.font, .size = size, .color = NT_RGBA8(240, 244, 250, 255)};
    nt_text_renderer_draw(&style, (const float *)model, text);
}
