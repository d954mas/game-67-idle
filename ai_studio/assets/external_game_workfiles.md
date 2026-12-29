# Game sources and workfiles

A private game's repository is the default home for the files needed to build,
edit and reproduce its work. Use Git LFS for binary sources and ordinary Git
for text. A new contributor with the right repository and license access
should be able to restore the work without the original workstation.

## Classification

| Material | Location |
| --- | --- |
| Runtime assets and release deliverables | Existing game paths and packaging rules |
| Editable scenes, layered artwork, recordings, animation and media projects | `art-source/binary/<area>/<work>/` in the game's Git LFS |
| Required inputs such as linked textures, model donors, palettes, baked maps and source footage | Git LFS alongside the master, or reuse an existing tracked file |
| Generators, text projects, export steps, licenses, manifests and checksums | Ordinary Git outside the binary subtree |
| Reproducible builds, autosaves, review captures and caches | Local `build/` or `tmp/` |
| Inputs that cannot be stored in the repository | Authorized private storage with a recovery record in Git |

Keep enough to resume unfinished work and reproduce accepted results. A
required input may be small. A large file may be a disposable export. Avoid
duplicate copies, unused pack contents and rejected trials. Keep the current
name across revisions so Git retains the history.

## Approved Masters In Git LFS

1. Confirm the game repository, its visibility and who can read it. Review the
   rights for the master, linked files and embedded inputs. Apply the
   [Git boundary](#git-boundary) to every file.
2. Run `git lfs install --local` at the game root. If the template rule is absent,
   run `git lfs track "art-source/binary/**"` and review `.gitattributes`.
   Keep this rule scoped to source files. Leave public history and existing
   shipping assets in place.
3. Copy the necessary files to `art-source/binary/<area>/<work>/`. Preserve
   relative links or document how to relink them. Put the manifest, scripts
   and instructions outside `binary/`. Keep the build independent of the
   authoring files so lightweight worktrees can leave them as pointers.
4. Stage only reviewed paths. Check `git check-attr filter -- <path>`,
   `git lfs ls-files --long` and `git show :<path>` for each master. The staged
   pointer must contain the input's SHA-256 and exact byte size. Check the
   staged diff for unrelated files, secrets and unintended filter changes.
5. After pushing, compare the remote branch with the local commit. Retrieve
   the masters using `git lfs pull --include="art-source/binary/**" origin`
   with an empty LFS cache. If the checkout already has the content, use
   `git lfs fetch` for that commit with the same empty cache. Compare the
   downloaded bytes and SHA-256 with the manifest. Run `git lfs fsck --objects HEAD`.
6. Verify links, dependencies and the relevant edit or export path without
   relying on the previous storage location. Preserve originals until the
   transfer is verified and their removal is authorized.

## Migrating existing work

Older manifests use paths relative to `<YandexDisk>/gamedev/games/<game-id>/`.
Treat them as provenance. Look up the actual files, compare hashes and keep
the source-to-repository mapping. Prefer the repository copy when reopening a
project. New work does not require a Yandex Disk folder.

When a referenced file is missing, has a different hash or cannot be stored
under its license, record the gap and keep the only copy safe. A pointer
alone does not prove that the remote holds the object.

## Manifest contract

Record each repository path, byte size, SHA-256, origin, author or generator,
license evidence, role, revision or acceptance record, editor, dependencies
and derived asset or export process. For older sources include the original
logical path. For a necessary external dependency record its approved location,
exact version or hash and retrieval instructions. Avoid machine-specific
absolute paths, private download links and credentials.

## Git boundary

- Public repositories, including the Studio, accept only materials cleared for
  public distribution. Keep private game files inside their own repositories.
- In a private game, preserve needed third-party and purchased inputs in LFS
  when the license allows that storage, provider and audience. Record the
  terms, scope and access limits in the game. Use the smallest sufficient
  subset. Keep a full source package only when restoration requires it and
  the terms cover it. The game's `assets/PURCHASED_EXPORTS.md` documents the
  grant for shipping exports. That grant alone does not cover original files.
- If permission is unclear or the terms forbid repository storage, keep the
  source in authorized storage. Record how a licensed developer recovers it.
  Private storage never grants permission to redistribute a file publicly.
- Keep plaintext credentials, private keys, local profiles and raw player
  data out of Git and LFS. When the owner requests an encrypted backup, use
  an established encryption tool and keep the recovery key outside the
  repository. Verify decryption of the downloaded copy before cleanup.
