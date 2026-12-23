// Runs the image tools' Python scripts from Node.
//
// The interpreter comes from the Studio config only. A missing environment or
// package is an error whose message names the setup command.
import { resolve } from "node:path";

import { studioPythonPath } from "../../../../dev_environment/python.mjs";
import { runPythonScript } from "./worker.mjs";

const SETUP_COMMAND = "node ai_studio/dev_environment/python_setup.mjs";

// args[0] is the script path, absolute or relative to `root`; the rest is its argv.
// The warm worker keeps the interpreter and numpy/Pillow loaded between calls.
export async function runPython(root, args) {
  const python = studioPythonPath(root);
  try {
    const { stdout } = await runPythonScript(root, python, resolve(root, args[0]), args.slice(1));
    return stdout;
  } catch (error) {
    const detail = String((error && (error.stderr || error.message)) || "").trim();
    if (/ModuleNotFoundError|No module named|ImportError/.test(detail)) {
      throw new Error(`${detail}\nMissing Python dependency in the studio venv (${python}); reinstall: ${SETUP_COMMAND}`);
    }
    throw new Error(detail || (error && error.message) || "python worker failed");
  }
}
