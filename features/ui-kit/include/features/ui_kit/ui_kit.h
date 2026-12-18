#ifndef FEATURE_UI_KIT_WIDGETS_H
#define FEATURE_UI_KIT_WIDGETS_H

// The widget half of the design system: ui_theme.h holds the styles,
// ui_metrics.h holds the sizes, and this turns the two into the pieces a
// screen is built from. A screen that reaches past this to the engine
// widgets has to restate the layer order, the CSS conversion and the touch
// floor, and that is exactly how two screens start looking like two different
// games.
//
// Two tiers live here. The primitives (panel, tile, scrim, label, button
// plate, meter) are the surfaces; the composites below them (a labelled
// button, a counter, a badge, a sheet, a settings row) are the things a
// screen writes first.
//
// Text here takes `const char *`, not a localized handle: the kit does not know
// how its consumer localizes. A consumer with a localization wrapper keeps ONE
// place where its string type becomes a raw pointer and calls these from there.

#include "clay.h"
#include "ui/nt_ui.h"
#include "ui/nt_ui_button.h"
#include "ui/nt_ui_checkbox.h"
#include "ui/nt_ui_label.h"
#include "ui/nt_ui_slider.h"

#include "features/ui_kit/ui_metrics.h"
#include "features/ui_kit/ui_shape_pack.h"
#include "features/ui_kit/ui_theme.h"

#include <stdbool.h>

// Z-order inside one Clay zIndex: the walker sorts by layer, then by
// declaration, so a lower layer draws behind. Every surface uses THESE numbers;
// a screen with its own layer constants sorts against a different scale and
// cannot be stacked predictably against one that uses the kit's.
//
// All surfaces share one layer so tree order stacks them: a surface nested in
// another draws over it at any depth. Icons keep their own layer because they
// use the sprite material, and interleaving them with surfaces splits batches.
#define UI_LAYER_SCRIM 0
#define UI_LAYER_SURFACE 1
#define UI_LAYER_ICON 2
#define UI_LAYER_TEXT_SHADOW 3
#define UI_LAYER_TEXT 4

// ---- primitives -----------------------------------------------------------

// A plate: the panel art with the kit's slice9 scale. The caller owns the
// declaration (position, size, padding); everything about the surface is here.
// A plate takes no id of its own (the engine assigns one); wrap it when the
// ui.tree needs a name.
void ui_kit_panel_begin(nt_ui_context_t *ctx, const Clay_ElementDeclaration *decl);
void ui_kit_panel_end(nt_ui_context_t *ctx);

// The light card surface a list row or an item sits on.
void ui_kit_tile_begin(nt_ui_context_t *ctx, const Clay_ElementDeclaration *decl);
void ui_kit_tile_end(nt_ui_context_t *ctx);

// The dim under a modal. Emit it before the plate. `occludes` makes it swallow
// the pointer, so the world under it stops reacting; without it the caller
// decides what stays interactive.
//
// It floats at zIndex 0 on purpose: the walker sorts one zIndex by UI layer,
// so plates the screen draws under it on a higher layer stay undimmed, but a
// panel at a higher zIndex is laid out after any engine slider thumb inside
// it, which the walker rejects. A sheet (ui_kit_sheet_begin) dims everything
// and holds no slider; a scrimmed panel holds the slider and dims the ground.
void ui_kit_scrim(nt_ui_context_t *ctx, bool occludes);

// Text at the kit's ramp. `style` is a theme label style, whose font_size is in
// CSS pixels; this is the only conversion point a screen needs.
void ui_kit_label(nt_ui_context_t *ctx, const char *text, const nt_ui_label_style_t *style);
void ui_kit_label_scaled(nt_ui_context_t *ctx, const char *text, const nt_ui_label_style_t *style, float factor);

// The same line with the kit's drop shadow under it: for text that has to stay
// readable over the world rather than over a plate. `id` plus `slot` only has to
// be unique among the shadowed labels of one frame. The `on_world` role is the
// outlined alternative, one label and no floating child.
void ui_kit_label_shadowed(nt_ui_context_t *ctx, const char *id, int slot, const char *text,
                           const nt_ui_label_style_t *style);

// A label style at the size it was authored in. Use when a caller must adjust a
// style (a colour lerp, an alignment) before emitting it.
nt_ui_label_style_t ui_text(const nt_ui_label_style_t *kit_style);
nt_ui_label_style_t ui_text_scaled(const nt_ui_label_style_t *kit_style, float factor);

// The button plate. The caller owns the outer element that carries the stable
// ui.tree id and the outer size; this fills it, centres the content, and is the
// one place the press feel lives. Emit the label between begin and end. Returns
// this frame's interaction (hold and double-click come from it).
nt_ui_interaction_t ui_kit_button_begin(nt_ui_context_t *ctx, uint32_t id, nt_ui_button_style_t *style, bool enabled);
bool ui_kit_button_end(nt_ui_context_t *ctx);

// A button in a look of the caller's. `idle` is the plate; a press comes from
// ui_kit_look_state (an outside lip sinks in place of the engine's offset).
typedef struct {
    ui_kit_panel_style_t idle;
    // The disabled plate; NULL = `idle` in the theme's flat off fill.
    const ui_kit_panel_style_t *disabled;
    // The hit box grows to at least this many UI units each way about the
    // plate's centre, so a short plate stays short and still meets a finger;
    // 0 = the plate itself.
    float reach;
} ui_kit_button_look_t;

// The plate in `look`, drawn as a shape under either theme (needs
// ui_kit_shape_bind). Close with ui_kit_button_end.
nt_ui_interaction_t ui_kit_button_begin_styled(nt_ui_context_t *ctx, uint32_t id, const ui_kit_button_look_t *look, bool enabled);

// ---- looks ----------------------------------------------------------------

// The shapes the kit draws its own surfaces with under the shape theme, as
// styles a game starts from and changes (a gradient, a gloss, a checker, a
// radius) before handing them to ui_kit_panel_begin_styled,
// ui_kit_radial_begin_styled or ui_kit_button_begin_styled. They read the
// current theme, so they follow a repaint; tints are 0xAABBGGRR.
ui_kit_panel_style_t ui_kit_look_panel(void);
ui_kit_panel_style_t ui_kit_look_tile(void);
// The button plate, which is also ui_kit_plate_begin's.
ui_kit_panel_style_t ui_kit_look_button(uint32_t tint);
// The band across the top of a titled plate: round on top only.
ui_kit_panel_style_t ui_kit_look_header(void);
// The meter's recessed track and the pill inside it.
ui_kit_panel_style_t ui_kit_look_track(void);
ui_kit_panel_style_t ui_kit_look_fill(uint32_t tint);
// The disc `size` UI units across: its rim grows with it.
ui_kit_radial_style_t ui_kit_look_disc(uint32_t tint, float size);

// A meter: the kit's recessed track with a tinted pill riding inside it, drawn
// to fill the element the caller has open. `ratio` is clamped to 0..1,
// `fill_tint` is 0xAABBGGRR, and the two sizes are UI units.
void ui_kit_meter(nt_ui_context_t *ctx, float w, float h, float ratio, uint32_t fill_tint);

// A static tinted container: the button plate (ledge and all) or the round
// thumb in `tint` 0xAABBGGRR, holding the caller's children like a tile does.
// Where a screen would reach for a Clay rectangle with a border: the engine
// draws those without antialiasing, the art is antialiased at every scale.
void ui_kit_plate_begin(nt_ui_context_t *ctx, const Clay_ElementDeclaration *decl, uint32_t tint);
void ui_kit_plate_end(nt_ui_context_t *ctx);
// Under the shape theme the disc's `decl` must size its width FIXED: the rim
// scales with it (asserted).
void ui_kit_disc_begin(nt_ui_context_t *ctx, const Clay_ElementDeclaration *decl, uint32_t tint);
void ui_kit_disc_end(nt_ui_context_t *ctx);

// The theme slider and scroll bar at this frame's size: the theme carries CSS
// pixels, the engine wants UI units. Pointers into a kit-owned copy that keeps
// the engine's memoized regions between frames; the copy follows a repaint.
nt_ui_slider_style_t *ui_kit_slider_style(const ui_metrics_t *m);
nt_ui_scroll_style_t *ui_kit_scroll_style(void);

// A packed 0xAABBGGRR token as the colour Clay takes.
Clay_Color ui_kit_color(uint32_t abgr);

// A row height no interactive element goes below, in UI units.
Clay_SizingAxis ui_kit_hit_height(const ui_metrics_t *m);

// ---- composites -----------------------------------------------------------

// The four button roles. A screen picks a role, never a colour.
typedef enum {
    UI_KIT_BUTTON_NEUTRAL = 0, // the light tile surface, dark ink
    UI_KIT_BUTTON_CONFIRM,     // yes, the main action, a purchase for coins (green)
    UI_KIT_BUTTON_AD,          // a rewarded ad, and nothing else (blue)
    UI_KIT_BUTTON_DANGER       // destructive (red)
} ui_kit_button_kind_t;

nt_ui_button_style_t *ui_kit_button_style(ui_kit_button_kind_t kind);
const nt_ui_label_style_t *ui_kit_button_label_style(ui_kit_button_kind_t kind);

// A labelled button in an element the caller sizes. `id` is the ui.tree name
// of that element; the plate underneath derives its own from it. Returns
// clicked.
bool ui_kit_button(nt_ui_context_t *ctx, const char *id, const char *label, ui_kit_button_kind_t kind, bool enabled,
                   Clay_SizingAxis w, Clay_SizingAxis h);
// The same with an icon before the label; `label` NULL makes it icon-only.
bool ui_kit_icon_button(nt_ui_context_t *ctx, const char *id, nt_atlas_region_ref_t *icon, const char *label,
                        ui_kit_button_kind_t kind, bool enabled, Clay_SizingAxis w, Clay_SizingAxis h);
// Pure interaction read (hovered, pressed, hold_secs, ...) for a button emitted
// by ui_kit_button / ui_kit_icon_button under `id`.
nt_ui_interaction_t ui_kit_button_interaction(nt_ui_context_t *ctx, const char *id);

// The round dismiss mobile players look for: a `hit`-sized neutral circle
// with the kit's close glyph in ink, or `label` (the cross the consumer's font
// packs) when no glyph is bound, floating on the top-right corner of the
// element that is open. A floating's zIndex is relative to the floating it
// sits in, so it lands in its panel's own band. Returns clicked.
bool ui_kit_close_button(nt_ui_context_t *ctx, const char *id, const char *label);

// A square icon on the icon layer, `size` UI units. The ref is by pointer
// because the engine memoizes the resolved region into it.
void ui_kit_icon(nt_ui_context_t *ctx, nt_atlas_region_ref_t *icon, float size);
// The same in a colour: the kit's glyphs are white masks, so ink on a light
// plate and white on an action fill are one region.
void ui_kit_icon_tinted(nt_ui_context_t *ctx, nt_atlas_region_ref_t *icon, float size, uint32_t tint);
// The same in a colour and turned by `angle`: Y-up radians, counter-clockwise,
// about the icon's centre, as the radial style measures it. 0xFFFFFFFF = the
// glyph as drawn. The turn is render-only; the layout box stays square.
void ui_kit_icon_rotated(nt_ui_context_t *ctx, nt_atlas_region_ref_t *icon, float size, uint32_t tint, float angle);
// The theme's glyph by name, for `ui_kit_icon*` and the icon button. The
// pointer is into g_ui_theme, where the engine memoizes the resolved region.
nt_atlas_region_ref_t *ui_kit_icon_ref(ui_icon_t icon);

// A counter: tile plate, icon, number in the `counter` role. A wallet, a
// resource, a score.
void ui_kit_counter(nt_ui_context_t *ctx, const char *id, nt_atlas_region_ref_t *icon, const char *text);

// A meter with a caption riding on it, in an element of the given size.
// `caption` may be NULL.
void ui_kit_meter_captioned(nt_ui_context_t *ctx, const char *id, float w, float h, float ratio, uint32_t fill_tint,
                            const char *caption, const nt_ui_label_style_t *caption_style);

// A small round count pinned to the top-right corner of the open element.
void ui_kit_badge(nt_ui_context_t *ctx, const char *text);

// A titled plate: the panel with the header band across its top carrying
// `title` in the header role, the round close on the corner when `close_label`
// is given, and the body under it with the kit's padding. `id` names the
// plate in the ui.tree; the close derives "<id>/close". Returns whether the
// close was clicked this frame. A sheet is this inside the engine modal.
bool ui_kit_dialog_begin(nt_ui_context_t *ctx, const char *id, const char *title, const char *close_label,
                         Clay_SizingAxis w, Clay_SizingAxis h);
void ui_kit_dialog_end(nt_ui_context_t *ctx);

// A dialog in looks of the caller's, drawn as shapes under either theme.
// `header.checker_px` lays the checker over the band. `close` NULL is the round
// neutral close on the corner; set, the close is a square button in that look
// at the band's right end, centred on its height, its glyph in the title
// colour. `title` NULL is the theme's header_title. Sizes are UI units; 0 takes
// the kit's.
typedef struct {
    ui_kit_panel_style_t panel;
    ui_kit_panel_style_t header;
    const ui_kit_button_look_t *close;
    const nt_ui_label_style_t *title;
    float header_h;    // the band; 0 = the touch height
    float title_inset; // the title from the band's left end; 0 = the body's side padding
    float close_size;  // the square close's face, its lip added under it; 0 = 0.82 of the band
    float close_inset; // the square close from the band's right end; 0 = as far as from its top
    float rule_h;      // a line across the plate under the band; 0 = none
    uint32_t rule_rgb; // 0xRRGGBB
    bool calm_scroll;  // a body that scrolls drops the band's checker
} ui_kit_dialog_look_t;

// The theme's own dialog as a look to change: panel, header band, round close.
ui_kit_dialog_look_t ui_kit_dialog_look(void);

// ui_kit_dialog_begin in `look`. Its body also scrolls when its content of the
// last frame is taller than the safe area leaves for it, under the header,
// whose close stays put; a body that fits has no scroll and no scissor. The
// decision holds within half a touch height of the limit, so the scissor
// never flickers. Close with ui_kit_dialog_end. An engine slider in a
// scrolling body inside a sheet trips the walker (see ui_kit_scrim): keep a
// slider dialog a scrimmed panel, not a sheet.
bool ui_kit_dialog_begin_styled(nt_ui_context_t *ctx, const char *id, const char *title, const char *close_label,
                                Clay_SizingAxis w, Clay_SizingAxis h, const ui_kit_dialog_look_t *look);

// A sheet: the engine modal (backdrop, occluder, Esc and backdrop close,
// open/close tween) carrying the kit's panel with a title row. Declare it at
// ROOT level, never inside a scroll or clip. The engine's overlay stack holds
// whether it is open: ui_kit_sheet_open opens it, nt_ui_close(ctx,
// nt_ui_id(id)) closes it, and Esc, the backdrop and the round close close it
// too. Returns whether the body is declared this frame (open, or fading out);
// then emit the body and call ui_kit_sheet_end. `title` NULL = no title row;
// `close_label` NULL = no round close on the corner (the caller's actions
// close it).
// `h` <= 0 fits the content.
void ui_kit_sheet_open(nt_ui_context_t *ctx, const char *id);
bool ui_kit_sheet_begin(nt_ui_context_t *ctx, const char *id, const char *title, const char *close_label, float w,
                        float h);
void ui_kit_sheet_end(nt_ui_context_t *ctx);
// The sheet with its dialog in `look` (ui_kit_dialog_begin_styled); close it
// with ui_kit_sheet_end.
bool ui_kit_sheet_begin_styled(nt_ui_context_t *ctx, const char *id, const char *title, const char *close_label,
                               float w, float h, const ui_kit_dialog_look_t *look);

// The engine toggle, checkbox and radio in the kit's own art (theme fields
// `toggle`, `checkbox`, `radio`). Pointers, not copies: the engine memoizes
// the resolved atlas regions into the style it is handed. A shape theme that
// packs no switch art has no such style; its rows below draw shapes instead.
nt_ui_checkbox_style_t *ui_kit_toggle_style(void);
nt_ui_checkbox_style_t *ui_kit_checkbox_style(void);
nt_ui_checkbox_style_t *ui_kit_radio_style(void);

// Settings rows, one touch height each. The label fills the row; the control
// sits at its end (toggle) or its start (checkbox, radio). Each returns true
// the frame its value changed. Under a shape theme without the switch art the
// controls are kit buttons holding shapes: a pill with its knob, a box with
// the check glyph, a ring with a dot.
bool ui_kit_toggle_row(nt_ui_context_t *ctx, const char *id, const char *label, bool *value, bool enabled);
bool ui_kit_checkbox_row(nt_ui_context_t *ctx, const char *id, const char *label, bool *value, bool enabled);
bool ui_kit_radio_row(nt_ui_context_t *ctx, const char *id, const char *label, int *selected, int my_value, bool enabled);

// A slider row in shapes of the caller's. Sizes are UI units; 0 takes the
// kit's. The track and the thumb take their heights from the theme slider.
typedef struct {
    ui_kit_panel_style_t track;
    ui_kit_panel_style_t fill;  // rides inside the track's contour
    ui_kit_panel_style_t knob;  // a radius of half its height draws a disc
    const nt_ui_label_style_t *text; // caption and value; NULL = the theme label
    float caption_w; // the caption's column; set, the row is one line in a hand too
    float value_w;   // the value's column, right-aligned after the track
    float gap;       // between the columns
} ui_kit_slider_look_t;

// The theme's own slider shapes as a look to change.
ui_kit_slider_look_t ui_kit_slider_look(void);

// A slider row the way the studio's settings screens lay it out: caption
// beside the track across a desk, above it in a hand, and `value_text` ("70%",
// NULL for none) in its own column after the track. `row_width` is the row's
// own width in UI units. Returns true the frame the value changed. The engine
// slider keeps the input; with `look`, or under a shape theme without the
// slider art, the kit draws the track, the fill and the thumb, the thumb where
// the engine reports it.
bool ui_kit_slider_row(nt_ui_context_t *ctx, const char *id, const char *caption, const char *value_text,
                       float *value, bool enabled, float row_width, const ui_kit_slider_look_t *look);

// A pick-one row in looks of the caller's. Sizes are UI units; 0 takes the
// kit's.
typedef struct {
    ui_kit_button_look_t option;     // an option not picked
    ui_kit_button_look_t picked;     // the picked option
    const nt_ui_label_style_t *text; // the options' text; NULL = the button labels
    float label_w;  // the label's column with its space after it; set, the row is one line in a hand too
    float gap;      // between the options
    float option_h; // an option's height; 0 = the touch height
} ui_kit_choice_look_t;

// A pick-one row with every option on the line: the label, then `count`
// equal segments, the picked one in the confirm look (or `look->picked`).
// Segment `i` is named "<id>/<i>" in the ui.tree. Segments keep their touch
// zones apart (ui_kit_choice_cells). Returns true the frame `*selected` changed.
bool ui_kit_choice_row(nt_ui_context_t *ctx, const char *id, const char *label, const char *const *options, int count,
                       int *selected, bool enabled, const ui_kit_choice_look_t *look);

// A dropdown in looks of the caller's. Sizes are UI units; 0 takes the kit's.
typedef struct {
    ui_kit_button_look_t trigger;
    float trigger_h;                         // 0 = the touch height
    const ui_kit_panel_style_t *arrow_plate; // a square plate `arrow_box` across under the arrow; NULL = the bare glyph
    float arrow_box;
    float arrow;                             // the glyph's side
    uint32_t arrow_tint;                     // 0xAABBGGRR; 0 = the theme ink, 0xFFFFFFFF = as drawn
    float inset;                             // the text from the trigger's left end
    ui_kit_panel_style_t list;               // the open list's plate
    float list_pad;                          // inside the list; rows sit half of it apart
    ui_kit_button_look_t row, picked;
    float row_h;
    const nt_ui_label_style_t *text;         // NULL = the neutral button label
    const char *mark;                        // after the picked row's text; NULL = none
    const nt_ui_label_style_t *mark_style;
    bool above;                              // the list opens above the trigger (it flips at the screen's edge)
} ui_kit_dropdown_look_t;

// A pick-one row: the label fills the row, the trigger names the current
// option and opens the list of all of them. The list's open state is the
// engine overlay stack's; a pick, Esc or a press outside closes it, and a
// disabled row closes it and opens nothing. `list_width` is the
// trigger's width in UI units. The trigger is named "<id>/current" and row `i`
// "<id>/<i>" in the ui.tree. Returns true the frame `*selected` changed. The
// list is the engine's flat combo; under a shape theme without the button art
// the trigger is the neutral button look with the down glyph.
bool ui_kit_dropdown_row(nt_ui_context_t *ctx, const char *id, const char *label, const char *const *options,
                         int count, int *selected, bool enabled, float list_width);
// The same in `look`: the trigger and the rows are kit buttons and the list is
// a light-dismiss popup in `look->list`. A game that only calls this one links
// none of the engine combo.
bool ui_kit_dropdown_row_styled(nt_ui_context_t *ctx, const char *id, const char *label, const char *const *options,
                                int count, int *selected, bool enabled, float list_width,
                                const ui_kit_dropdown_look_t *look);

#endif /* FEATURE_UI_KIT_WIDGETS_H */
