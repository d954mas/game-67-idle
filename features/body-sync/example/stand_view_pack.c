/* Packs what the viewer's debug drawer writes text with: the engine's monospaced face and its
   text shaders. Runs at build time from the engine's root, so the resource ids are the
   engine's asset paths. */
#define NT_BUILD_MAX_ASSETS 16
#include "nt_builder.h"

#include <stdio.h>

int main(int argc, char *argv[]) {
    if (argc != 3) {
        (void)fprintf(stderr, "usage: body_sync_view_pack <pack.ntpack> <header_dir>\n");
        return 1;
    }
    NtBuilderContext *ctx = nt_builder_start_pack(argv[1]);
    if (!ctx) {
        (void)fprintf(stderr, "%s: cannot start the pack\n", argv[1]);
        return 1;
    }
    nt_builder_set_header_dir(ctx, argv[2]);
    nt_builder_add_shader(ctx, "assets/shaders/slug_text.vert", NT_BUILD_SHADER_VERTEX);
    nt_builder_add_shader(ctx, "assets/shaders/slug_text.frag", NT_BUILD_SHADER_FRAGMENT);
    nt_builder_add_font(ctx, "assets/fonts/DejaVuSansMono.ttf", &(nt_font_opts_t){.charset = NT_CHARSET_ASCII "\xE2\x80\xA6", .resource_name = "stand_view/mono"});

    /* The panel behind the text: one white pixel the sprite renderer stretches and tints. */
    nt_builder_add_shader(ctx, "assets/shaders/sprite.vert", NT_BUILD_SHADER_VERTEX);
    nt_builder_add_shader(ctx, "assets/shaders/sprite.frag", NT_BUILD_SHADER_FRAGMENT);
    nt_atlas_opts_t atlas_opts = nt_atlas_opts_defaults();
    atlas_opts.pixels_per_unit = 1.0F;
    atlas_opts.compress = (nt_basisu_encode_opts_t){0};
    NtAtlasBuild *atlas = nt_atlas_begin(ctx, "stand_view_panel", &atlas_opts);
    static const uint8_t white[4] = {255, 255, 255, 255};
    nt_atlas_sprite_opts_t white_opts = nt_atlas_sprite_opts_defaults();
    white_opts.name = "white";
    nt_atlas_add_raw(atlas, white, 1, 1, &white_opts);
    nt_atlas_commit(atlas);

    nt_build_result_t r = nt_builder_finish_pack(ctx);
    nt_builder_free_pack(ctx);
    return r == NT_BUILD_OK ? 0 : 1;
}
