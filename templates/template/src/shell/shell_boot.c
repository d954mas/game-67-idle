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
#ifndef NT_PLATFORM_WEB
#include "fs/nt_fs.h"
#endif
#endif
#if defined(NT_PLATFORM_WEB)
#include "features/startup_pack.h"
#include <emscripten.h>

static nt_hash32_t s_boot_pack;
static nt_pack_state_t s_boot_state;
static bool s_boot_mounted;

EM_JS(void, report_pack_failure, (void), {
    window['__showAssetLoadFailure']();
})

bool shell_boot_step_pack(void) {
    if (s_boot_state == NT_PACK_STATE_FAILED) { return false; }
    nt_resource_step();
    if (s_boot_state != NT_PACK_STATE_READY) {
        s_boot_state = nt_resource_pack_state(s_boot_pack);
        if (s_boot_state == NT_PACK_STATE_FAILED) { report_pack_failure(); }
    }
    return s_boot_state == NT_PACK_STATE_READY;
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
#ifndef NT_PLATFORM_WEB
    nt_fs_init();
#endif
    nt_resource_init(&(nt_resource_desc_t){0});
    // One slot per BLOB asset (sounds, music, data) across every mounted pack; a full pool asserts.
    nt_blob_init(1024);
    nt_resource_register_type(NT_ASSET_BLOB, &(nt_resource_type_desc_t){.activate = nt_blob_activate, .deactivate = nt_blob_deactivate});
#ifdef NT_PLATFORM_WEB
    s_boot_pack = nt_hash32_str("game");
    s_boot_mounted = startup_pack_open(s_boot_pack, 100, "assets/game.ntpack");
    s_boot_state = s_boot_mounted ? NT_PACK_STATE_REQUESTED : NT_PACK_STATE_FAILED;
    if (!s_boot_mounted) { report_pack_failure(); }
#endif
    game_music_pack_init();
#endif

    // Every fragment registers before init; the session loads them in shell_tick_init.
    game_save_register_fragment(&game_state_fragment);
    game_save_init();
}

void shell_boot_shutdown(void) {
#if defined(NT_PLATFORM_WEB) || GAME_MUSIC_PACK_ENABLED
    game_music_pack_shutdown();
#ifdef NT_PLATFORM_WEB
    if (s_boot_mounted) { nt_resource_unmount(s_boot_pack); }
#endif
    nt_resource_shutdown();
    nt_blob_shutdown();
#ifndef NT_PLATFORM_WEB
    nt_fs_shutdown();
#endif
    nt_http_shutdown();
    nt_hash_shutdown();
#endif
    nt_gfx_shutdown();
    nt_input_shutdown();
    nt_window_shutdown();
}
