@AGENTS.md

## Claude orchestration overlay

When delegation is chosen under `AGENTS.md`, select an explicit role/model; do
not let a subagent inherit Fable, because delegated packets do not need its cost.
Subagents execute one bounded packet and do not re-delegate; the two roles below
have no Agent tool.

- Reasoning, research, or adversarial review: deep-reasoner (Opus).
- Mechanical already-decided work: fast-worker (Sonnet).
