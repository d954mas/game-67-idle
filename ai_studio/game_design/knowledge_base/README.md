# Game design knowledge base

Knowledge that holds for any game: Markdown pages, not a tracker or a pipeline.

- `knowledge/`: conclusions, checklists and methods.
- `sources/`: notes on the articles, talks, games and documents behind them.
- Anything that names one game, its numbers, screenshots, decisions or playtests lives
  in that game's `design/`, not here. Work status lives on the Taskboard.

Change an existing page before adding one, and add a new page to the lists below. A page
starts with `type`, `title`, `description` and `tags` in its frontmatter.

## Evidence

- Write the source note first, then the conclusion with a link to it.
- A source note names the author, the link, the date checked, and what the source does and
  does not prove. Give a timestamp, page or frame where a claim rests on one.
- Label claims: `observed` (seen in the source), `user-provided`, `secondary` (someone
  else's analysis), `inferred` or `unknown`.
- Search snippets, thumbnails, store copy and memory do not prove mechanics.
- A design is grounded in a reference only when a saved study of that reference backs it.
- When evidence is thin, write down the gap.

## Knowledge

- [Steam marketing](knowledge/steam_marketing.md): what Valve documents, measurement and
  hypotheses; [release timing](knowledge/steam_release_timing.md) around Next Fest.
- [Как сделать и проверить игровой трейлер](knowledge/game_trailers.md) — выбор сцен,
  сценарий по времени, просмотр без звука и сравнение двух монтажей.
- [Game pitch](knowledge/game_pitch.md) to a publisher, partner or investor.
- [Reference deconstruction](knowledge/reference_deconstruction.md): how to study a game
  before building something like it.
- [First-session bot report](knowledge/balance_tuning.md): reading economy pacing from a
  deterministic run.

## Sources

- [Polden Workshop — как делают трейлеры](sources/polden_workshop_2026-12-28/README.md) —
  гайд на двух языках, примеры, 41 карточка производства и рекомендации Valve для Steam.
- [Core loop, пилларс и хук](sources/core_loop_pillars_hook_2026-12-01.md) — материалы встречи с Вячеславом Байрамовым о проверке игровой идеи.
- [Как довести проект до инвестора](sources/indie_investor_pitch_2026-11-30.md) — конспект лекции о трекшне, команде, бюджете и рисках инди-проекта.
- [Game Caster: AI-Powered Game Marketing](sources/game_caster_ai_marketing_2026-11-05.md) —
  все 28 слайдов, ограничения статистики и уточнения по документации Valve.
- [Reddit: сообщества для обсуждения маркетинга](sources/reddit_marketing_communities_2026-11-03.md) —
  первичные правила для аналитики, обратной связи и саморекламы.
- [Chris Zukowski: 60 marketing mistakes](sources/chris_zukowski_60_marketing_mistakes_2026-11-03.md) —
  all 60 topics with PDF pages, corrections against current Steam rules, and his blog.
- [Steam calendar and Next Fest](sources/steam_calendar_next_fest_2026-11-02.md) —
  release-date rules, spring 2027 dates, and evidence about post-festival crowding.
- [Pitch Deck Template — Mark Shumarov](sources/pitch_deck_miro_mark_shumarov_2026-11-02.md) —
  local notes from the Miro board: structure, evidence, publisher needs, and delivery.
- [Steam marketing: Valve documentation](sources/steam_marketing_valve_2026-11-02.md) —
  marketing experiments, visibility, wishlists, and UTM measurement limits.
- [D2R Mobile: мобильное управление для RPG](sources/d2r_mobile_touch_controls_2026-10-13.md) — навыки, выбор цели, подход к объектам и жесты инвентаря; документация и код, без проверки на устройстве.
- [Smash Fest: 30 levels](sources/smash-fest-physics/README.md) — measured shot counts,
  level structures and material behavior.
- [Max Power Gaming: Roblox player needs](sources/maxpower_roblox_player_needs_2026-06-17.md) —
  accessible progression against active mastery in the Roblox top 50.
- [VOODOO's 2026 hits](sources/voodoo_new_big_three_hybrid_casual_2026-06-15.md) — genres,
  revenue estimates and monetization of three hybrid-casual games.
