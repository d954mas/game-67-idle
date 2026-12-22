@AGENTS.md

## Claude orchestration overlay

When delegation is chosen under `AGENTS.md`, select an explicit role/model; do
not let a subagent inherit Fable, because delegated packets do not need its cost.
Subagents execute one bounded packet and do not re-delegate; the two roles below
have no Agent tool.

- Mechanical already-decided work: fast-worker (Sonnet). This is the default for
  edits from a decided plan, builds, test runs, screenshots and bulk checks.
- Architecture, hard bugs, or adversarial review: deep-reasoner (Opus). Not for
  work whose steps are already known: split the packet and send that part to
  fast-worker.

## Waiting for commands

When you cannot continue without a command's result, run it in the foreground
with `timeout` up to 600000 ms: the answer comes the moment it ends. Use the
background only when you have other work meanwhile or the command may run longer
than 10 minutes. Never wait with a fixed `sleep N`; loop with a short sleep until
the log shows success or failure, and match both so a crash ends the wait.
