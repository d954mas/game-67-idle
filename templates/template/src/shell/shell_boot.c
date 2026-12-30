#include "shell/shell.h"

#include "game_save.h"
#include "game_state.h"
#include "game_music_pack.h"
#include "graphics/nt_gfx.h"
#include "input/nt_input.h"
#include "window/nt_window.h"
#if defined(NT_PLATFORM_WEB) || GAME_MUSIC_PACK_ENABLED
#include "blob/nt_blob.h"
#include "http/nt_http.h"
#include "nt_pack_format.h"
#include "resource/nt_resource.h"
#endif
#if defined(NT_PLATFORM_WEB)
#include "features/startup_pack.h"
#include <emscripten.h>

static nt_pack_t s_boot_pack;
static bool s_boot_taken, s_boot_failed;

EM_JS(void, report_pack_failure, (void), {
    window['__showAssetLoadFailure']();
})

bool shell_boot_step_pack(void) {
    if (s_boot_failed) { return false; }
    nt_http_update();
    /* A lost context reads the pack again, so it can fail after it was taken. */
    const nt_pack_state_t state = nt_resource_pack_state(s_boot_pack);
    if (state == NT_PACK_STATE_READY) {
        nt_resource_assign_all(s_boot_pack);
        nt_resource_close(s_boot_pack);
        s_boot_taken = true;
    } else if (state == NT_PACK_STATE_FAILED) {
        s_boot_failed = true;
        report_pack_failure();
        return false;
    }
    nt_resource_step();
    return s_boot_taken;
}
#endif

/* Runs after nt_engine_init and the window title, both of which main.c owns. */
void shell_boot_init(void) {
    g_nt_window.width = 1280U;
    g_nt_window.height = 720U;
    nt_window_init();
    nt_input_init();
    const nt_gfx_desc_t graphics = nt_gfx_desc_defaults();
    nt_gfx_init(&graphics);
#if defined(NT_PLATFORM_WEB) || GAME_MUSIC_PACK_ENABLED
    nt_http_init();
    nt_resource_init();
    // One slot per BLOB asset (sounds, music, data) of every pack; a full pool asserts.
    nt_blob_init(1024);
    nt_resource_register_type(NT_ASSET_BLOB, nt_blob_activate, nt_blob_deactivate);
#ifdef NT_PLATFORM_WEB
    s_boot_pack = startup_pack_open("assets/game.ntpack");
#endif
    game_music_pack_init();
#endif

    // Every fragment registers before init; the session loads them in shell_tick_init.
    game_save_register_fragment(&game_state_fragment);
    game_save_init();
}

void shell_boot_shutdown(void) {
#if defined(NT_PLATFORM_WEB) || GAME_MUSIC_PACK_ENABLED
    nt_resource_shutdown();
    nt_blob_shutdown();
    nt_http_shutdown();
    nt_hash_shutdown();
#endif
    nt_gfx_shutdown();
    nt_input_shutdown();
    nt_window_shutdown();
}
