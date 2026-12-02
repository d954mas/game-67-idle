#ifndef BODY_SYNC_STAND_VIEW_TEXT_H
#define BODY_SYNC_STAND_VIEW_TEXT_H

#include <stdbool.h>
#include <stdint.h>

/* Screen-space text for the debug drawer: the engine's text renderer with DejaVu Sans Mono on a
   translucent panel the sprite renderer draws, both from a pack built beside the viewer. It owns
   the engine's file, hash, resource, atlas, material and font modules, which a drawer with its
   own assets starts itself instead. */

bool stand_view_text_init(const char *pack_path);
void stand_view_text_shutdown(void);
/* Once a frame, outside a pass: loads and links what is still on its way. True once the font,
   the panel and both programs are ready. */
bool stand_view_text_step(void);
/* Inside a pass: `text` from the top-left corner of a `width` x `height` framebuffer over a
   panel sized to it. Binds its own screen projection as the frame globals. */
void stand_view_text_draw(const char *text, uint32_t width, uint32_t height);

#endif
