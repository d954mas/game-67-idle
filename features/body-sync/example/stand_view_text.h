#ifndef BODY_SYNC_STAND_VIEW_TEXT_H
#define BODY_SYNC_STAND_VIEW_TEXT_H

#include <stdbool.h>
#include <stdint.h>

/* Screen-space text for the debug drawer: the engine's text renderer with DejaVu Sans Mono from
   a pack built beside the viewer. It owns the engine's file, hash, resource, material and font
   modules, which a drawer with its own assets starts itself instead. */

bool stand_view_text_init(const char *pack_path);
void stand_view_text_shutdown(void);
/* Once a frame, outside a pass: loads and links what is still on its way. True once the font
   and the program are ready. */
bool stand_view_text_step(void);
/* Inside a pass: `text` from the top-left corner of a `width` x `height` framebuffer, over a
   dark panel the caller draws through `panel` (x, y, w, h in pixels from the bottom-left). */
void stand_view_text_draw(const char *text, uint32_t width, uint32_t height, void (*panel)(float x, float y, float w, float h, void *ctx),
                          void *ctx);

#endif
