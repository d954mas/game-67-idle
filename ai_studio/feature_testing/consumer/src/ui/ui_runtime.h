#ifndef GAME_UI_RUNTIME_H
#define GAME_UI_RUNTIME_H

#include "game_input.h"
#include "font/nt_font.h"
#include "material/nt_material.h"
#include "resource/nt_resource.h"
#include "ui/nt_ui.h"

#include <stdbool.h>

// Owns the engine UI stack (sprite renderer + slice9 atlas + nt_ui context) so
// game systems only build widgets. The shell drives it: init in shell_boot.c -> begin/build/end per
// frame -> teardown. Reuses boot's text material + font (one glyph atlas).
//
//   if (ui_runtime_begin(dt, input)) { game_scenes_build_ui(ui_runtime_ctx()); ui_runtime_end(); }
/* font_filled is the owner's flag, true once the font holds its face. */
void ui_runtime_init(nt_material_t text_material, nt_font_t font, const bool *font_filled);

// Binds atlas/font when ready, sets the UI projection, opens the nt_ui frame.
// Returns false (skip widget build) until the atlas + font + materials are ready.
bool ui_runtime_begin(float dt, const game_input_frame_t *input);
bool ui_runtime_ready(void);

// Closes the frame, walks the tree, records the sprite + text draws into the open pass.
void ui_runtime_end(void);

// Sizes come from the ui-kit feature, not from here: ui_runtime_begin opens the
// frame (ui_frame_begin) and every screen reads ui_metrics().

void ui_runtime_restore_gpu(void);
void ui_runtime_shutdown(void);
nt_ui_context_t *ui_runtime_ctx(void);

#endif /* GAME_UI_RUNTIME_H */
