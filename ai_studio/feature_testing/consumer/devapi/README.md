# DevAPI smoke bot

`smoke_bot.py` starts the consumer, checks the DevAPI commands it needs, the
`settings/gear` element, the render gate, a screenshot, `game.state.schema`,
`game.state.get` and `game.iteration.proof`. From the Studio root:

```powershell
node ai_studio/feature_testing/consumer/tools/game.mjs native --devapi
node ai_studio/dev_environment/python_run.mjs ai_studio/feature_testing/consumer/devapi/smoke_bot.py --exe ai_studio/feature_testing/consumer/build/devapi-debug/bin/game.exe
node ai_studio/dev_environment/python_run.mjs -m unittest discover -s ai_studio/feature_testing/consumer/devapi -p "*_test.py"
```

How to drive a game from a script:
`ai_studio/runtime_automation/README.md#a-session-of-your-own`.

The bot fails when drawing goes on after `render.set_enabled` turned it off: the
present phase must skip its draw pass while `nt_app_render_enabled()` is false, or a
fast-forwarded run stays slow without an error.
