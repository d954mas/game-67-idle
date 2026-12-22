# Codex Agent Catalog

Codex loads every TOML file in this folder as a custom subagent. A file defines
`name`, `description` and `developer_instructions`; `model`,
`model_reasoning_effort` and `sandbox_mode` are inherited from the session when
omitted. Global subagent limits stay under `[agents]` in `.codex/config.toml`.

The two roles are the same as Claude's in `.claude/agents/`; change them together.
For search and ordinary work use the built-in `explorer` and `worker`.

When and how to delegate: `AGENTS.md`, "Agent Roles". What is enforced and what is
advice: `ai_studio/core_harness/workflow/README.md#enforcement-boundary`.
