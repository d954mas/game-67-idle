# Character controls

## Purpose

Compose keyboard and touch actions for a Y-up character and turn a camera using pointer displacement. Callers own input capture, bindings, sensitivity preferences, movement speed, camera constraints and rendering.

## Public surface

Include `features/character_controls/character_controls.h`. Supply finite coordinates and gains.

- `character_merge_input` sums signed axes and unions caller-defined pressed and held action masks.
- `character_planar_from_camera` rotates movement about Y, with forward along −Z at zero yaw. The vector retains partial stick strength and caps the length of diagonal movement at one.
- `character_look_delta` converts pointer displacement to yaw and pitch in radians. Gains use radians per input unit. Pass the device's own nonnegative percentage, where 100 preserves the supplied gains.
- `character_touch_step` consumes one frame of touch or pen contacts with stable IDs. All positions, deltas and layout dimensions use the same logical units, with Y increasing downward. Supply a positive radius and a nonnegative dead zone smaller than the radius. Contacts starting on UI stay out of gameplay. Each stick or look finger keeps its role until release or disappearance. A release can carry the final look displacement. Zero the caller-owned state when changing input contexts.

## Validation

The standalone CTest exercises simultaneous input, camera rotation, diagonal limits, sensitivity scaling, split movement reports, UI exclusion, crossing touch regions, release-frame displacement and cleanup. See [installation](INSTALL.md).

## Compatibility

PATCH preserves the public types and coordinate conventions. MINOR adds compatible operations. MAJOR changes signatures, units, ownership behavior or type layout.

## Extension points

Games choose the stick region and radius, exclude their own UI contacts at press time, and assign game-specific action bits before combining input sources.
