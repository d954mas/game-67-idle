---
name: nt-design-knowledge
description: "Maintain cited game-design sources and reusable knowledge; route game-specific findings into that game's private design knowledge."
---

# NT Design Knowledge

## Where it goes

- `ai_studio/game_design/knowledge_base/knowledge/`: rules that hold for any game.
- `ai_studio/game_design/knowledge_base/sources/`: notes on reusable sources.
- `games/<game-id>/design/knowledge/`, in the game's own folder: anything that
  names one game, its numbers, screenshots, decisions or playtests. Its sources
  go in `sources/` there.
- Taskboard: work status. `tmp/`: extracts and rejected material.

Edit an existing page before adding one. Model a new file on a recent
neighbour, frontmatter included, and link it from
`knowledge_base/README.md`.

## Evidence

- Write the source note first, then the conclusion with a link to it.
- A source note names the author, link, date checked, and what the source does
  and does not prove. Give a timestamp, page or frame where a claim rests on one.
- Label claims `observed`, `secondary`, `inferred` or `unknown`.
- Search snippets, thumbnails, store copy and memory do not prove mechanics.
- Say a design is grounded in a reference only when a saved study of that
  reference backs it: `knowledge_base/knowledge/reference_deconstruction.md`.
- When evidence is thin, write down the gap.
