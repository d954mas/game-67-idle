# localization

## Purpose

Every player-visible string of a game is data in `content/loc/strings.json`.
`scripts/loc.py` compiles it into typed C accessors with plurals, number formats of
each language and a fallback chain that never paints a raw key.

The module knows nothing about any game or key vocabulary. It depends on the engine
only.

## Public surface

`loc.h`, `loc_font_packs.h`, the generated outputs listed in `feature.json.outputs`
and the generator commands in `feature.json`.

## The data

```json
{
  "languages": {
    "ru": { "group_separator": " ", "group_min_digits": 5, "decimal_separator": "," },
    "en": { "group_separator": ",", "group_min_digits": 4 }
  },
  "fallback": "ru",
  "strings": {
    "common.close": { "ru": "ЗАКРЫТЬ", "en": "Close" },

    "upgrades.requires": {
      "args": { "parent": "str", "n": "int" },
      "ru": "Нужно {parent} Ур {n}",
      "en": "Requires {parent} Lv {n}"
    },

    "upgrades.coins_needed": {
      "args": { "n": "int:group" },
      "plural_on": "n",
      "ru": { "one": "нужна {n} монета", "few": "нужно {n} монеты",
              "many": "нужно {n} монет" },
      "en": { "one": "need {n} coin", "other": "need {n} coins" }
    }
  }
}
```

### Argument types

Declared explicitly, never inferred from the placeholder name.

| type | generated C parameter | rendering |
|---|---|---|
| `int` | `int64_t` | plain digits |
| `int:group` | `int64_t` | digit grouping from the **language block** |
| `float:1`, `float:2` | `float` | fixed decimals, mark from the **language block** |
| `float:g` | `float` | shortest round-trip (`%g`), same mark |
| `str` | `LocStr` | verbatim |

The marks are language data: Russian groups from five digits with a space and
separates with a comma, English groups from four with a comma and separates with a
dot. `decimal_separator` defaults to `"."`; it may not equal `group_separator` or
contain a digit.

A formatter outside this module, such as an abbreviated `1,2m`, takes the mark as a
parameter, and the call site passes `loc_decimal_separator()`.

### Escaping

`{{` and `}}` are literal braces. `%` is literal everywhere — the generator
emits the interpolation template and `loc.c` walks it directly, so no printf
format string ever originates at a call site.

### Plurals

`plural_on` names the numeric argument that selects the form. Each language's
required category set comes from its rule, which the generator derives from the
language code, or from an explicit `"plural_rule"` in the language block for a code it
does not know. The set must match exactly: a missing form is an error, and so is one
the rule never selects. English needs `one` and `other`; Russian and Polish need
`one`, `few` and `many`, with no `other`; Japanese, Chinese, Korean, Turkish, Hungarian and
Indonesian only `other`.
`PLURAL_RULES` in `loc.py` lists all rules and locales.

The rules are ported from the studio's Defold i18n project, which follows an older
CLDR snapshot: French has no `many`, Portuguese and Hebrew are plain one/other. Keep
them that way. `loc.c` carries the same rules in C, and `test_loc_e2e` compares the two
halves, so change both.

A fractional value always takes `other`: a `plural_on` bound to a float type must
declare exactly `other` in every language.

## The generated C

```c
typedef struct { const char *s; } LocStr;

typedef enum LocLang { LOC_LANG_RU = 0, LOC_LANG_EN = 1, LOC_LANG_COUNT } LocLang;
typedef enum LocKey  { LOC_COMMON_CLOSE = 0, /* … */ LOC_KEY_COUNT } LocKey;
typedef enum LocKey0 { LOC0_COMMON_CLOSE = 0, /* … */ LOC0_COUNT } LocKey0;

LocStr loc_common_close(void);
LocStr loc_upgrades_requires(LocStr parent, int64_t n);
LocStr loc_by_key(LocKey0 key);
```

Three properties fall out:

- A raw `const char *` cannot be passed where localized text belongs — `LocStr`
  is a struct, so it does not compile. `loc_raw()` is the explicit, greppable
  escape hatch.
- `loc_by_key` takes `LocKey0`, so a key with arguments cannot be resolved
  without them — `loc_by_key(LOC_UPGRADES_REQUIRES)`, which would paint
  `Нужно {parent} Ур {n}` on screen braces and all, is a compile error. Data
  tables that carry a key (a node's name, an ability's description) type the
  field `LocKey0`.
- Keys are never assembled by string concatenation. The data table carries the
  key; nesting one localized string inside another is a `str` argument fed by
  `loc_by_key`.

`loc_strings.gen.txt` carries the source text beside each key, so grep works
from the Russian on screen back to the key without changing the API header:

```text
upgrades.requires: ru "Нужно {parent} Ур {n}"  en "Requires {parent} Lv {n}"
```

Key → identifier mangling is not injective (`a.b_c` and `a_b.c` both give
`a_b_c`), so the generator builds the identifier set and hard-errors on a
collision.

## Return storage

Zero-argument keys return a pointer into the static table — no copy, no length
limit, so a long description never allocates. Formatted strings come from the
engine's per-frame arena (`g_nt_mem_scratch`, sized exactly), valid until
the next reset. Copy it if it must outlive the frame. The arena is reset at the top of
the frame, before anything allocates (`INSTALL.md`).

## Asserts and fallbacks

What generated code cannot produce asserts: an unbound table (`loc_init()` not
called), a key, language or plural argument index out of range, a `LocKey0` the corpus
never declared, too many arguments, a malformed table at bind time.

What legitimately happens falls back: a language with no text for a key, an absent OS
locale passed to `loc_lang_from_code` (returns -1), a buffer too small for the grouped
form in `loc_group_i64` (drops separators, never digits).

## Numbers that have no key

`int:group` renders a number *inside* a key's text. A coin readout or a bare
price is the whole string and has no text around it, so it has no key —
`loc_group_i64(value, buf, sizeof buf)` groups it for the active language.
Reach for it instead of a game-side thousands formatter, which is one
language's typography applied to all of them.

## Line ends for text without spaces

A label that breaks only at spaces and newlines leaves a Japanese or Chinese
sentence in one line. `loc_wrap(text, width, measure, user)` returns the text
with a newline wherever a line must end, so such a label needs nothing else.
The caller supplies the measure function, so the module stays free of fonts and
UI: it asks for one code point at a time.

A line ends at a space, or between two characters when either is an ideograph,
a kana or a full-width form. Closing punctuation and small kana never start a
line; an opening bracket never ends one. Hangul breaks at its spaces. A run
with no such place that is wider than the line is cut where it overflows. The
result comes from the per-frame arena, as `loc_format`'s does; text that
already fits is returned as it was given.

## Fallback

`active language → fallback language → the key itself`. The fallback language
is complete by construction (the generator errors on a hole), so a missing
translation shows the authoring language — obviously untranslated but
meaningful — rather than `settings.volume.master`. The bare key is the
emergency case only.

Debug builds log the first fallback per key:
`[LOC] no 'en' for upgrades.locked_at (using ru)`. Deduplicated per key per
session — the UI rebuilds every frame, so an undeduplicated warning would emit
sixty lines a second. `loc_fallback_log_count()` exposes the count for tests.

## Generator validation

`loc.py generate` fails on:

- a placeholder present in one language and absent in another
- an argument declared but used by no form, or used but not declared
- a plural form the language's rule requires, missing — or an extra one the
  rule can never select
- no text for the fallback language
- a mangled-identifier collision
- a key not matching `^[a-z][a-z0-9_]*(\.[a-z][a-z0-9_]*)+$`
- a malformed or unbalanced brace, or a control character other than tab/newline
- an unknown language code with no explicit `plural_rule`
- `ё` or `Ё` in Russian copy, and a `ru` or `be` language whose `alphabet` does
  not declare `ё` (see below)

and warns (without failing) on a missing non-fallback translation.

Placeholder parity is checked per language over the union of that language's
forms, not per form: an English `one` form may read "need a coin" as long as
some form in English still uses `{n}`.

## The letter Russian copy does not spell out

Russian text in a corpus writes `е`, never `ё`: packed fonts often lack that glyph and
the word renders with a hole. The generator refuses the letter instead of replacing it,
so the source and the screen hold the same string. Belarusian requires `ё`, and `be`
is exempt.

The `alphabet` of `ru` and `be` must still declare `ё`, or the generator refuses the
block: text the game did not write, such as a portal player name, would draw a box.
`loc.py fonts` checks that every packed face can render every declared codepoint.

## Adding a language

1. `strings.json`: the `languages` block and the translations.
2. The `language` enum in the game's `state/settings.schema.json`.
3. A font that has the script's glyphs. `loc.py fonts` names what is missing.

## Validation

```powershell
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R "test_loc|loc_generator" --output-on-failure
```

## Extension points

A game extends through data only: new keys, new languages (see *Adding a
language*), and an explicit `plural_rule` for a language code the generator does
not know. A new argument type, a new return-storage policy, or a change to the
fallback chain is a module change and belongs here, not in a game's tree.

## Languages in a second font pack

A language with thousands of letters costs the first download more than its players are worth to the
others, so its glyphs live in a second pack the game streams to every player right after the first
(`loc_font_packs.h`). Once it is in, any language switches at once. One rule: while the face is not here the
fallback language shows, and when it lands the screen switches. The choice is kept from the moment it is
made, so a settings pick saves at once. The feature fetches nothing: the pack is one of the game's own stages.

The pack languages share one `nt_font`: the pack's face first, then the common face. The face comes first
because the common face keeps the endonyms so a language list can name a language before the pack lands
(`scripts/font_charset.py --split-cjk`), and those can be the same codepoints in another hand.

`scripts/gen_cjk_fonts.py` makes the face: its languages' copy cut from their OTFs, converted to the quadratic
outlines the engine stores and given the common face's metrics, which sources of one `nt_font` must share.
Japanese and Simplified Chinese draw a few codepoints differently; the first source named wins, which is
readable in both. It writes `provenance.json` beside the face.
