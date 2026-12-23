# AI game-dev pipeline

A shared Studio for making games with AI agents: tools, reusable features,
templates and design knowledge. The repository root is not a game. Agent rules
are in `AGENTS.md`; the Studio's commands and modules are in
[ai_studio/README.md](ai_studio/README.md).

## First setup

```powershell
git submodule update --init --recursive
node ai_studio/dev_environment/python_setup.mjs --base-python "C:\Path\To\Python312\python.exe"
node ai_studio/dev_environment/python_check.mjs
```

## Work on a game

Creating a game: [games/README.md](games/README.md). From a game's folder:

```powershell
node tools/game.mjs native
node tools/game.mjs scenario
node tools/game.mjs test
```

`native` builds the PC game and prints the path of its executable. `scenario`
lists the game's scripted paths, and with a name plays one from empty saves.
