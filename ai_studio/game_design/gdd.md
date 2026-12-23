# Game design package

How an idea becomes a design another agent can build from. A focused change updates only
the files it touches; a small one can live in the task or in an existing document. A new
game folder is made with `games/new_game.mjs` ([games/README.md](../../games/README.md)).

## Files

In the game's `design/`, only those the game needs:

- `concept.md`: hook, audience, platform, player fantasy, three pillars, what the game is not;
- `gdd.md`: the current accepted design, not an essay;
- `data/core_loop.json`, `data/ui_flow.json`; `data/combat.json` when there is danger or
  challenge; `data/asset_manifest.json` when art drives the work;
- `knowledge/`: accepted decisions, reference studies, playtest findings, sources.

Keep accepted decisions apart from ideas. An open question stays open instead of becoming
an invented certainty. When the code and a document disagree, say so.

## Order

1. **Concept.** Ask at most three questions, only ones whose answer changes the result:
   the closest reference and what exactly to borrow, what must be clear in the first five
   seconds, what would make the lead say "this is not my game".
2. **References.** Three to seven, each with borrow, avoid and copy-risk. One that drives
   the game gets a [study](knowledge_base/knowledge/reference_deconstruction.md).
3. **Fake shot.** One composed gameplay screen: the main object, the state and progress
   numbers, the primary action, a choice, the next goal and the result of the last action.
   A poster, a splash image or a lone character does not count. Stop here until the lead
   accepts or redirects it. Reuse an accepted one while the direction holds.
4. **First slice.** One to three player verbs, the rule behind each, a visible consequence,
   one blocked or failed state, one next goal. Extra economies, inventory, zones and meta
   wait until the loop is playable and the lead chooses them.
5. **Handoff.** What the player starts with, the first screen, action, reward, upgrade and
   visible change, exact numbers for any challenge, what is out of scope, the files to read
   in order, and the scenario that will prove it.

Keep a reference, a fake shot, a prepared asset and a picture of the running game apart:
each proves a different thing.

## Stop and reframe

- The lead says "not game art", "not gameplay" or "I do not see the game".
- Documents or lore grow while nothing is playable.
- Two visual attempts miss the same target.
- The rules, the challenge, the economy or the feedback are still vague at handoff.
- A decision exists only in the chat.
