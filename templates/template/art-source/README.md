# Editable project sources

Approved masters the team may need to revise.

| Path | Storage | Examples |
| --- | --- | --- |
| `art-source/binary/<area>/<work>/` | Git LFS, any file type | Blender scenes, layered artwork, editing and audio projects |
| `art-source/` outside `binary/` | ordinary Git | scripts, provenance, export steps, checksums |
| `release/` or the asset folders | ordinary Git | finished files: Steam PNGs, logos |

Before the first binary commit, run `git lfs install --local` in the game root and check
the rule: `git check-attr filter -- art-source/binary/steam/Wide.blend` must answer
`filter: lfs`. After staging, `git lfs ls-files` must list the file.

Keep file names stable between revisions. Next to the master, record the editor version,
the input sources, licenses, hashes and how to export. Keep autosaves, test renders and
unapproved work local. Never store restricted packs or third-party originals without
redistribution rights: check every embedded file. The full rule is in the Studio's
`ai_studio/assets/external_game_workfiles.md#approved-masters-in-git-lfs`.
