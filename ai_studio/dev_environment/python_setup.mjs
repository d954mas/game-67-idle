#!/usr/bin/env node
import { existsSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { spawnSync } from "node:child_process";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const venvPython = join(repoRoot, ".venv", process.platform === "win32" ? "Scripts/python.exe" : "bin/python");
const requirementsPath = join(repoRoot, "ai_studio", "python", "requirements.direct.txt");

function valueAfter(argv, flag) {
  const index = argv.indexOf(flag);
  return index >= 0 ? argv[index + 1] : "";
}

function run(command, args) {
  const result = spawnSync(command, args, { cwd: repoRoot, stdio: "inherit" });
  if (result.error || result.status !== 0) throw new Error(`command failed: ${command} ${args.join(" ")}`);
}

// The path file lends the packages of another Studio checkout. A linked .venv would do the same until someone deletes
// the checkout that holds the link, and the packages behind it.
const SHARED_PATHS = "studio_shared.pth";

function sitePackages(python) {
  const result = spawnSync(python, ["-c", "import sysconfig; print(sysconfig.get_path('purelib'))"], { encoding: "utf8" });
  if (result.error || result.status !== 0) throw new Error(`cannot locate the packages of ${python}: ${result.error?.message || result.stderr}`);
  return result.stdout.trim();
}

const sharedPaths = () => join(sitePackages(venvPython), SHARED_PATHS);
const shareFrom = valueAfter(process.argv.slice(2), "--share-from");
const ownPackages = process.argv.includes("--own-packages");
const basePython = valueAfter(process.argv.slice(2), "--base-python") || process.env.AI_STUDIO_BASE_PYTHON || "";
if (!existsSync(venvPython)) {
  if (!basePython || !existsSync(basePython)) {
    throw new Error("root .venv is missing; pass --base-python <absolute Python 3.12 executable> after repairing the user-level Python install");
  }
  run(resolve(basePython), ["-c", "import sys; raise SystemExit(0 if sys.version_info[:2] == (3, 12) else 1)"]);
  run(resolve(basePython), ["-m", "venv", ...(shareFrom ? ["--without-pip"] : []), ".venv"]);
  if (shareFrom) {
    const lender = join(resolve(shareFrom), ".venv", process.platform === "win32" ? "Scripts/python.exe" : "bin/python");
    writeFileSync(sharedPaths(), `${sitePackages(lender)}\n`, "utf8");
  }
}
const borrowed = existsSync(sharedPaths());
if (borrowed && ownPackages) {
  rmSync(sharedPaths());
  run(venvPython, ["-m", "ensurepip"]);
}
if (borrowed && !ownPackages) console.log(`packages are shared with ${readFileSync(sharedPaths(), "utf8").trim()}`);
else run(venvPython, ["-m", "pip", "install", "-r", requirementsPath]);
run(process.execPath, ["ai_studio/dev_environment/python_check.mjs"]);
