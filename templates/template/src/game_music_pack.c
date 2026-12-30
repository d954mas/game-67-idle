#include "game_music_pack.h"

#if GAME_MUSIC_PACK_ENABLED
#include "features/startup_pack.h"
#include "game_asset_paths.h"

static nt_pack_t s_pack; /* id 0 until music is first wanted */
static bool s_presented, s_wanted;

void game_music_pack_init(void) {
    s_pack = (nt_pack_t){0};
    s_presented = s_wanted = false;
}

void game_music_pack_after_present(void) { s_presented = true; }

void game_music_pack_update(bool wanted) {
    const bool requested_again = wanted && !s_wanted;
    s_wanted = wanted;
    if (!s_presented || !wanted) { return; }
    if (s_pack.id == 0U) {
        char path[GAME_ASSET_PATH_MAX];
        if (game_asset_paths_resolve("assets/music.ntpack", path, sizeof path)) { s_pack = startup_pack_open_optional(path); }
        return;
    }
    const nt_pack_state_t state = nt_resource_pack_state(s_pack);
    if (state == NT_PACK_STATE_READY) {
        nt_resource_assign_all(s_pack);
        nt_resource_close(s_pack);
    } else if (state == NT_PACK_STATE_FAILED && requested_again) {
        nt_resource_retry(s_pack);
    }
}
#else
void game_music_pack_init(void) {}
void game_music_pack_after_present(void) {}
void game_music_pack_update(bool wanted) { (void)wanted; }
#endif
