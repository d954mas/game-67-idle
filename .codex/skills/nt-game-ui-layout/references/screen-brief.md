# Screen Brief

Fill this in when the lead asks to take a screen through Claude Design. Attach screenshots of the current screen, adjacent screens and the
clean scene with regions the UI must not cover. Unknown items stay marked
unknown; do not invent mechanics or numbers.

- **Screen and game:** name, priority (normal / high).
- **Player goal:** the player wants to ... The task is done when ...
- **Context:** how often it is opened, time pressure, whether gameplay
  continues under it.
- **Path:** entry → decision → success / cancel / error recovery.
- **Actions:** primary, secondary, what can be undone, what is irreversible.
- **Content:** what the player compares; sample data; minimum / typical /
  maximum item counts; the longest string in the longest locale.
- **States:** empty, locked, loading, error, maxed; exceptions to the game's
  UI rules.
- **Keep clear:** scene regions, portal reserved zones, HUD that stays visible.
- **Input:** touch, mouse, keyboard, gamepad — which apply.
- **Lead's feedback so far:** quoted, with the date.
- **Engine limits:** what `nt_ui`/ui-kit cannot do today (no grid wrap, no
  gamepad focus, no tab look), so the design does not depend on it unannounced.
- **Wanted back:** layout(s) for each orientation the game supports.
