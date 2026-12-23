# image/_bridge: running Python from Node

`runPython` sends the script to a long-lived worker (`worker.mjs`, `worker.py`), so
Python and numpy, scipy and Pillow load once and later calls start at once. The
script runs its normal `__main__` with the same arguments.

- The interpreter comes from `pythonPath` in `ai_studio/studio.config.json` only. A
  missing environment is an error that names
  `node ai_studio/dev_environment/python_setup.mjs`.
- A crashed request fails loudly and is not retried; the next one starts a new worker.
- An idle worker stops after five minutes. `AI_STUDIO_IMAGE_WORKER_IDLE_MS` changes
  that for tests.
