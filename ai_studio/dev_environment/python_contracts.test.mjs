import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { cpSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, realpathSync, rmSync, writeFileSync } from "node:fs";
import { delimiter, dirname, join, relative, resolve } from "node:path";
import { tmpdir } from "node:os";
import test from "node:test";

import { studioPythonPath } from "./python.mjs";

const root = resolve(import.meta.dirname, "../..");
const runner = "node ai_studio/dev_environment/python_run.mjs";
const runnerPath = join(root, "ai_studio", "dev_environment", "python_run.mjs");
const activeContracts = [
  "features/game-state/README.md",
  "features/game-state/INSTALL.md",
  "features/items-core/README.md",
  "features/items-core/INSTALL.md",
  "features/items-core/scripts/items_cli.py",
  "features/items-core/scripts/items_cli_test.py",
  "features/progression-core/README.md",
  "features/progression-core/scripts/generate_progression_tracks.py",
  "templates/template/README.md",
  "ai_studio/feature_testing/consumer/devapi/README.md",
  "ai_studio/assets/items_viewer/README.md",
  "ai_studio/assets/tools/image/README.md",
  "ai_studio/assets/tools/image/_bridge/README.md",
  "ai_studio/assets/tools/image/alpha_dualplate/dual_plate_pair_gate.py",
  ".codex/skills/nt-asset-image-generation/SKILL.md",
];

function pythonFixture(t, pythonPath = ".venv") {
  const fixtureRoot = mkdtempSync(join(tmpdir(), "studio-python-"));
  t.after(() => rmSync(fixtureRoot, { recursive: true, force: true }));
  mkdirSync(join(fixtureRoot, "ai_studio"), { recursive: true });
  writeFileSync(join(fixtureRoot, "ai_studio", "studio.config.json"), JSON.stringify({
    schema: "ai_studio.studio_config.v1", pythonPath,
  }));
  return fixtureRoot;
}

test("studioPythonPath resolves the configured root venv on Windows and POSIX", (t) => {
  const fixtureRoot = pythonFixture(t);
  const windowsPython = join(fixtureRoot, ".venv", "Scripts", "python.exe");
  const posixPython = join(fixtureRoot, ".venv", "bin", "python");
  mkdirSync(dirname(windowsPython), { recursive: true });
  mkdirSync(dirname(posixPython), { recursive: true });
  writeFileSync(join(fixtureRoot, ".venv", "pyvenv.cfg"), "home = fixture\n");
  writeFileSync(windowsPython, "fixture");
  writeFileSync(posixPython, "fixture");

  assert.equal(studioPythonPath(fixtureRoot, "win32"), windowsPython);
  assert.equal(studioPythonPath(fixtureRoot, "linux"), posixPython);
});

test("studioPythonPath rejects missing, external, and non-root venv interpreters", (t) => {
  const missing = pythonFixture(t);
  assert.throws(() => studioPythonPath(missing, "win32"), /not found/);

  const external = pythonFixture(t, "C:/Python312/python.exe");
  assert.throws(() => studioPythonPath(external, "win32"), /root \.venv/);

  const other = pythonFixture(t, "tools/.venv");
  assert.throws(() => studioPythonPath(other, "win32"), /root \.venv/);
});

test("active ordinary Python contracts do not advertise ambient launchers", () => {
  for (const file of activeContracts) {
    const text = readFileSync(join(root, file), "utf8");
    assert.doesNotMatch(text, /\bpy\s+-3\.12\b|(?:^|(?<!`)`)python(?:3)?\s+(?=[\w./<])/gm, file);
  }
});

test("feature command metadata uses the canonical Studio Python runner", () => {
  for (const file of ["features/game-state/feature.json", "features/items-core/feature.json", "features/progression-core/feature.json"]) {
    const metadata = JSON.parse(readFileSync(join(root, file), "utf8"));
    for (const [name, command] of Object.entries(metadata.commands || {})) {
      assert.ok(command.startsWith(`${runner} `), `${file} commands.${name}`);
    }
  }
});

test("canonical Python runner prepends repo imports and preserves ambient PYTHONPATH", () => {
  const ambient = join(root, "tmp", "ambient-python-modules");
  const output = execFileSync(process.execPath, [
    runnerPath,
    "-c",
    "import os; print(os.environ['PYTHONPATH'])",
  ], {
    cwd: root,
    encoding: "utf8",
    env: { ...process.env, PYTHONPATH: ambient },
  }).trim();
  assert.equal(output, `${root}${delimiter}${ambient}`);
});

test("Python environment check reports missing distributions and continues checking pins", (t) => {
  const fixtureRoot = mkdtempSync(join(tmpdir(), "studio-python-missing-"));
  t.after(() => rmSync(fixtureRoot, { recursive: true, force: true }));
  writeFileSync(join(fixtureRoot, "sitecustomize.py"), [
    "import importlib.metadata as metadata",
    "def missing_version(name):",
    "    raise metadata.PackageNotFoundError(name)",
    "metadata.version = missing_version",
    "",
  ].join("\n"));

  const result = spawnSync(process.execPath, [join(root, "ai_studio/dev_environment/python_check.mjs")], {
    cwd: root,
    encoding: "utf8",
    env: { ...process.env, PYTHONPATH: fixtureRoot },
  });
  assert.equal(result.status, 1);
  assert.equal(result.stderr, "");
  const report = JSON.parse(result.stdout);
  assert.ok(report.pins.length > 1);
  assert.deepEqual(report.mismatches, report.pins.map((pin) => `${pin}: missing`));
});

test("a shared environment borrows packages through a path file and never links to them", (t) => {
  const checkout = realpathSync.native(mkdtempSync(join(tmpdir(), "studio-python-shared-")));
  t.after(() => rmSync(checkout, { recursive: true, force: true }));
  cpSync(join(root, "ai_studio/dev_environment"), join(checkout, "ai_studio/dev_environment"), { recursive: true });
  cpSync(join(root, "ai_studio/python"), join(checkout, "ai_studio/python"), { recursive: true });
  for (const file of ["config.mjs", "studio.config.json"]) cpSync(join(root, "ai_studio", file), join(checkout, "ai_studio", file));
  const base = execFileSync(studioPythonPath(root), ["-c", "import sys; print(sys._base_executable)"], { encoding: "utf8" }).trim();
  const setup = () => execFileSync(process.execPath, ["ai_studio/dev_environment/python_setup.mjs", "--base-python", base, "--share-from", root], { cwd: checkout, encoding: "utf8" });

  assert.match(setup(), /"mismatches": \[\]/);
  assert.match(setup(), /packages are shared with/, "a second run keeps the sharing");
  const python = studioPythonPath(checkout);
  const numpy = execFileSync(python, ["-c", "import numpy; print(numpy.__file__)"], { encoding: "utf8" }).trim();
  assert.equal(relative(root, numpy).split(/[\\/]/)[0], ".venv");
  const linked = readdirSync(join(checkout, ".venv"), { recursive: true, withFileTypes: true })
    .filter((entry) => entry.isSymbolicLink() && entry.name !== "lib64" && !entry.name.startsWith("python"));
  assert.deepEqual(linked.map((entry) => entry.name), []);
});
