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
    nt_builder_add_font(ctx, "assets/fonts/DejaVuSansMono.ttf", &(nt_font_opts_t){.charset = NT_CHARSET_ASCII, .resource_name = "stand_view/mono"});
    nt_build_result_t r = nt_builder_finish_pack(ctx);
    nt_builder_free_pack(ctx);
    return r == NT_BUILD_OK ? 0 : 1;
}
