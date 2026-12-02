# Startup pack loading

## Purpose

Load a required game pack with a bounded wait for stalled web requests.

## Public surface

`startup_pack_open` mounts the pack and starts the engine request. On the web, transient failures get ten attempts in total, with a 30-second idle timeout per attempt. Call `startup_pack_after_present` once after the first playable frame to restore unlimited background retries.

## Validation

Build the blank template for the web. Hold the pack request and check the loading screen, fail ten requests and click Reload, then allow the tenth attempt on the fresh page to succeed.

## Compatibility

PATCH preserves observable behavior. MINOR adds compatible API. MAJOR changes the retry contract or mount ownership.

## Extension points

The game supplies the pack ID, priority, path, resource activation and first playable frame. Its web shell owns the error message and Reload button.
