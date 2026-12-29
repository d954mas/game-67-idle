# Editable project sources

Keep the binary inputs needed to resume and reproduce this game in its own
Git LFS. Keep generators, text projects and the recovery record in ordinary Git.

| Path | Storage | Examples |
| --- | --- | --- |
| `art-source/binary/<area>/<work>/` | Git LFS | Blender scenes, linked textures, layered artwork, editing sessions and audio projects |
| `art-source/` outside `binary/` | Git | Scripts, provenance, licenses, export steps and checksums |
| `release/` or the asset folders | Existing game paths | Finished files, storefront PNGs and logos |

Check the rights for embedded and linked inputs. A private game can store
required third-party sources when the license covers this repository and its
readers. Public games require explicit clearance for public distribution.
Document any exception and how to retrieve dependencies that must stay external.

Run `git lfs install --local` in the game root. Confirm
`git check-attr filter -- art-source/binary/steam/Wide.blend` reports
`filter: lfs`. Check `git lfs ls-files --long` and the staged pointer.
Record the editor, input paths, origin, license evidence, SHA-256, byte size
and export instructions. Preserve stable names across revisions.

After pushing, download the files with a fresh LFS cache and compare the
hashes. Check that dependencies resolve without the previous workstation.
Keep originals until verification and cleanup approval. See the Studio's
`ai_studio/assets/external_game_workfiles.md#approved-masters-in-git-lfs`.
