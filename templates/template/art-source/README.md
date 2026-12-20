# Editable project sources

Keep approved editable masters here when the work needs to be revised later.
Check ownership and redistribution rights for every embedded file.

| Path relative to the game root | Storage | Examples |
| --- | --- | --- |
| `art-source/binary/<area>/<work>/` | Git LFS, any file type | Blender scenes, layered artwork, animation, editing and audio projects |
| `art-source/` outside `binary/` | Ordinary Git | Text projects, scripts, provenance, export steps, checksums |
| `release/` or existing asset paths | Ordinary Git | Steam PNGs, transparent logos, delivery files |

Before the first binary commit, install Git LFS and run `git lfs install --local` from the game root. Create a subfolder for the work. For a scene in `art-source/binary/steam/`, check the rule with `git check-attr filter -- art-source/binary/steam/Wide.blend`. Expect `filter: lfs`. Stage the file and verify `git lfs ls-files` before committing. A fresh checkout can retrieve the files with `git lfs pull`.

Keep filenames stable for subsequent revisions. Record the editor version, input sources, license, hashes and export instructions in a companion document. Keep autosaves, temporary renders and unapproved experiments local. Do not store restricted packs or third-party originals without redistribution rights.
