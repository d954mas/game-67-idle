# Startup pack loading

## Purpose

Open the packs of a game with the same waits in every game: a file natively, a URL on the web.

## Public surface

- `startup_pack_open`: a pack the game cannot start without. On the web transient failures get ten attempts, 0.5 to 2 seconds apart; then the pack is `NT_PACK_STATE_FAILED` and the web shell offers Reload.
- `startup_pack_open_optional`: a pack that may come late, such as music. On the web transient failures are repeated without end, 0.5 to 10 seconds apart. A 4xx answer or a broken file still fails it.

An attempt that brings no bytes for 30 seconds counts as failed. After that both are plain engine packs: the game waits for READY, fills fonts, calls `nt_resource_assign_all` and `nt_resource_close`.

## Validation

Build the blank template for the web. Hold the pack request and check the loading screen, fail ten requests and click Reload, then allow the tenth attempt on the fresh page to succeed.

## Extension points

The game supplies the path, the resource types and the first playable frame. Its web shell owns the error message and Reload button.
