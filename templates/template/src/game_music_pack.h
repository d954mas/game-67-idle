#ifndef GAME_MUSIC_PACK_H
#define GAME_MUSIC_PACK_H

#include <stdbool.h>

/* Brings the optional music pack once a frame was shown and music is wanted. The game declares the names of its tracks
 * and streams one when nt_resource_is_ready says so. nt_resource_shutdown releases the pack. */
void game_music_pack_init(void);
void game_music_pack_after_present(void);
/* Each frame. After a final failure, wanted off and on tries again. */
void game_music_pack_update(bool wanted);

#endif
