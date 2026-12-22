# Codex Agent Catalog

Codex loads every TOML file in this folder as a custom subagent. A file defines
`name`, `description` and `developer_instructions`; `model`,
`model_reasoning_effort` and `sandbox_mode` are inherited from the session when
omitted. Global subagent limits stay under `[agents]` in `.codex/config.toml`.

When and how to delegate: `AGENTS.md`, "Agent Roles". What is enforced and what is
advice: `ai_studio/core_harness/workflow/README.md#enforcement-boundary`.
