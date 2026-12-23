---
type: Game Design Guide
title: Game Design
description: Design source-of-truth map for this game.
tags: [game-design]
game_id: TODO
status: draft
---

# Game Design

This folder is the game-owned design source of truth.

## Map

- `knowledge/` - what this game has learned: accepted reference lessons, playtest and
  build findings, decisions. `knowledge/index.md` is its map.
- `knowledge/sources/` - notes on the references behind it. A note gives the link, the
  date checked, what the source proves and what it does not.

Add a document when there is something to record; `gdd.md` is the usual name for the
rules of the game. Numbers live in the game's code or content, and a document points to
them: a copy drifts from the original.

Rules that hold for any game go to the Studio's `ai_studio/game_design/knowledge_base/`,
work status to the Taskboard.
