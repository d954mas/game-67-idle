// Shared code of the matte stage and the CorridorKey cutout: repository root,
// configuration, the two Python interpreters, argv parsing and a spawn wrapper.
//
// Two interpreters: the repo `.venv` for in-repo tools, and CorridorKey's own venv
// (torch, cv2, OpenEXR) for the neural matte. A missing one is an error that names
// the fix; nothing is installed here.
import { spawn } from "node:child_process";
import { existsSync, mkdirSync, rmSync, writeFileSync } from "node:fs";
import { resolve } from "node:path";
import { fileURLToPath } from "node:url";

import { STUDIO_CONFIG_SCHEMA, loadStudioConfig } from "../../../config.mjs";
import { studioPythonPath } from "../../../dev_environment/python.mjs";

// _lib.mjs lives at ai_studio/assets/tools/video/ -> 4 up is the repo root.
const LIB_DIR = fileURLToPath(new URL(".", import.meta.url));
export const REPO_ROOT = resolve(LIB_DIR, "..", "..", "..", "..");

function looksAbsolute(value) {
  return /^([a-zA-Z]:[\\/]|[\\/])/.test(String(value || ""));
}

// The CorridorKey install lives outside the repository: `corridorKeyRoot` in the
// Studio config, or CORRIDOR_KEY_ROOT.
export function corridorKeyDir(root = REPO_ROOT) {
  const fromEnv = String(process.env.CORRIDOR_KEY_ROOT || "").trim();
  if (fromEnv) return resolve(fromEnv);
  const raw = String(loadStudioConfig(root).corridorKeyRoot || "").trim();
  if (!raw) {
    throw new Error(`studio config is missing corridorKeyRoot (schema ${STUDIO_CONFIG_SCHEMA})`);
  }
  return looksAbsolute(raw) ? resolve(raw) : resolve(root, raw);
}
// CorridorKey's uv-managed venv interpreter. Invoked DIRECTLY (not via `uv run`)
// on purpose: `uv run` re-syncs the pyproject and can strip the cuda extra.
// A missing venv is a LOUD error pointing at the install script.
export function corridorKeyPython(root = REPO_ROOT) {
  const abs = resolve(corridorKeyDir(root), ".venv", "Scripts", "python.exe");
  if (!existsSync(abs)) {
    throw new Error(
      `CorridorKey venv not found at ${abs}; install it by running ` +
        `"${resolve(corridorKeyDir(root), "Install_CorridorKey_Windows.bat")}" ` +
        `(or "uv sync --extra cuda" inside ${corridorKeyDir(root)}). ` +
        `CorridorKey is CC-BY-NC-SA-4.0 (asset-processing carve-out).`,
    );
  }
  return abs;
}

// --- tiny helpers -------------------------------------------------------------

// Minimal "--flag value" / "--bool" argv parser. Flags without a following
// value (next token is another --flag or end) become boolean true.
export function parseArgs(argv) {
  const out = {};
  for (let i = 0; i < argv.length; i += 1) {
    const tok = argv[i];
    if (!tok.startsWith("--")) continue;
    const key = tok.slice(2);
    const next = argv[i + 1];
    if (next === undefined || next.startsWith("--")) {
      out[key] = true;
    } else {
      out[key] = next;
      i += 1;
    }
  }
  return out;
}

export function sanitizeSlug(value, fallback = "run") {
  return (
    String(value || fallback)
      .trim()
      .replace(/[^a-zA-Z0-9_.-]+/g, "_")
      .replace(/^_+|_+$/g, "")
      .slice(0, 80) || fallback
  );
}

export function ensureDir(dir) {
  mkdirSync(dir, { recursive: true });
  return dir;
}

export function resetDir(dir) {
  rmSync(dir, { recursive: true, force: true });
  mkdirSync(dir, { recursive: true });
  return dir;
}

export function writeJson(path, obj) {
  writeFileSync(path, JSON.stringify(obj, null, 2) + "\n", "utf8");
  return path;
}

// Spawn a child, stream its stdout/stderr to the console (unless quiet), and
// resolve {code, stdout, stderr}. Rejects only on spawn failure; a nonzero exit
// resolves with the code so callers raise a LOUD, contextual error themselves.
export function runProcess(command, args, { cwd, env, quiet = false } = {}) {
  return new Promise((resolvePromise, rejectPromise) => {
    let child;
    try {
      child = spawn(command, args, {
        cwd,
        env: { ...process.env, ...(env || {}) },
        windowsHide: true,
      });
    } catch (error) {
      rejectPromise(error);
      return;
    }
    let stdout = "";
    let stderr = "";
    child.stdout.on("data", (chunk) => {
      stdout += chunk;
      if (!quiet) process.stdout.write(chunk);
    });
    child.stderr.on("data", (chunk) => {
      stderr += chunk;
      if (!quiet) process.stderr.write(chunk);
    });
    child.on("error", rejectPromise);
    child.on("close", (code) => resolvePromise({ code, stdout, stderr }));
  });
}

// Run a repo-venv Python script, LOUD on nonzero exit or missing-module. Mirrors
// the image _bridge's actionable "reinstall the venv" message.
export async function runRepoPython(scriptAbs, args, { root = REPO_ROOT, cwd, env } = {}) {
  const python = studioPythonPath(root);
  const { code, stdout, stderr } = await runProcess(python, [scriptAbs, ...args], { cwd, env });
  if (code !== 0) {
    const detail = (stderr || stdout || "").trim();
    if (/ModuleNotFoundError|No module named|ImportError/.test(detail)) {
      throw new Error(
        `${detail}\nMissing Python dependency in the studio venv (${python}); ` +
          `reinstall: node ai_studio/dev_environment/python_setup.mjs`,
      );
    }
    throw new Error(`repo python failed (exit ${code}) for ${scriptAbs}:\n${detail}`);
  }
  return stdout;
}
