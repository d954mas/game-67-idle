# Agent Surfaces

One source of skills and hooks, rendered into the files Codex and Claude expect.

| Edit | Generated from it |
| --- | --- |
| `.codex/skills/*/SKILL.md` | `.claude/skills/` and `.agents/skills/`: copies with links rebased; supporting files stay with the source |
| `hooks_sync.mjs` | `.codex/hooks.json`, and the hooks in `.claude/settings.json`, whose other keys are kept |

`.claude/settings.local.json` is never generated and never committed.

```powershell
node ai_studio/core_harness/agent_surfaces/sync.mjs
node ai_studio/core_harness/agent_surfaces/sync.mjs --check
```

Before changing a skill, read [skill authoring](skill_authoring.md).
