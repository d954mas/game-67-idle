# Settings

## Purpose

A settings screen to copy into a game, with the saved preferences behind it: master,
music and SFX volume, interface language, graphics.

## Public surface

`settings.h` holds the contract. The preferences are saved in the game's own state
fragment, `state/settings.schema.json`.

- **Startup order**, once the save has loaded: `settings_adopt_platform_language()`,
  `settings_apply_language()`, `settings_adopt_device_graphics()`. Until then every text
  shows the corpus fallback. Both `adopt` calls keep what the player picked. Call the
  first on every launch: Yandex requirement 2.14 expects the game to ask the SDK.
- **Language** is an index into `SettingsStateLanguage`; the schema fixes the order.
- **Layout.** The panel fits the safe area, its body scrolls and the Close row stays
  reachable. Wide screens put volume rows on one line.
- **Portal account.** Where `platform_sdk_auth_supported()`, a row shows the player's name
  or the login offer from `src/ui/login_prompt.c`. Its button opens the game's own
  confirm window (`login_confirm`) before the portal's dialog: Yandex requirement 1.2.1
  asks for that order. There is no logout, because portals have no such call.

## Validation

Build the consumer's settings and save tests and run
`node features/validate_contracts.mjs`.

## Compatibility

`feature.json.version` is exact SemVer. A copied game owns its revision.

- `1.3.0`: Graphics and Shadows rows over `features/graphics-quality`.
- `1.2.0`: the portal account row and the login offer.
- `1.1.1`: the panel fits the viewport, Close stays outside the scrolled part.
- `1.1.0`: language getter, setter and `settings_apply_language()`.

## Extension points

Add the game's own settings to the copied fragment and screen.
