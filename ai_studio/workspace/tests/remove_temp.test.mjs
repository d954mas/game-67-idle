import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import test from "node:test";

import { removeTemp } from "../remove_temp.mjs";

function write(root, path) {
  const file = join(root, path);
  mkdirSync(dirname(file), { recursive: true });
  writeFileSync(file, "draft");
}

function fixture(t) {
  const top = mkdtempSync(join(tmpdir(), "remove-temp-"));
  t.after(() => rmSync(top, { recursive: true, force: true }));
  const studio = join(top, "studio");
  const game = join(studio, "games", "private", "demo");
  write(game, "game.json");
  write(game, "src/main.c");
  write(game, "tmp/tracked/a.txt");
  for (const args of [["init", "-q"], ["add", "."]]) execFileSync("git", args, { cwd: game, stdio: "ignore" });
  execFileSync("git", ["init", "-q"], { cwd: studio, stdio: "ignore" });
  const options = { studioRoot: studio, base: join(top, "workspaces"), scratchBase: join(top, "scratch") };
  return { top, studio, game, remove: (...paths) => removeTemp(paths, options) };
}

test("named drafts are deleted from the temporary folders", (t) => {
  const { top, studio, game, remove } = fixture(t);
  const paths = [join(game, "tmp/take"), join(game, "build/old"), join(studio, "tmp/probe"), join(top, "scratch/123/scratchpad/work")];
  for (const path of paths) write(path, "deep/a.png");
  write(game, "tmp/other/a.png");
  assert.deepEqual(remove(...paths).map((result) => result.size), [5, 5, 5, 5]);
  assert.deepEqual(paths.filter((path) => existsSync(path)), []);
  assert.ok(existsSync(join(game, "tmp/other/a.png")));
  assert.equal(remove(paths[0])[0].missing, true, "a repeated removal is not an error");
});

test("nothing outside the temporary folders is deleted, whatever way the path takes", (t) => {
  const { top, studio, game, remove } = fixture(t);
  write(top, "shared/precious.txt");
  write(top, "scratch/123/notes/a.txt");
  write(top, "scratch/123/scratchpad/a.txt");
  mkdirSync(join(game, "build"));
  symlinkSync(join(top, "shared"), join(game, "tmp/way"), "junction");
  const paths = [
    join(game, "src"), `${game}/tmp/../src`, join(game, "tmp"), join(game, "build"), game, studio, join(top, "shared"),
    join(game, "tmp/way/precious.txt"), join(top, "scratch/123"), join(top, "scratch/123/notes"), join(top, "scratch/123/scratchpad"),
  ];
  for (const result of remove(...paths)) assert.match(result.reason || "", /outside the temporary folders/, result.path);
  for (const path of paths) assert.ok(existsSync(path), path);
});

test("what may still be needed stays", (t) => {
  const { top, game, remove } = fixture(t);
  write(top, "shared/precious.txt");
  for (const path of ["tmp/linked/a.png", "tmp/model/lamp.blend", "tmp/kept/.keep", "tmp/kept/take/a.png", "tmp/clone/.git/HEAD"]) write(game, path);
  symlinkSync(join(top, "shared"), join(game, "tmp/linked/shared"), "junction");
  const cases = [
    ["tmp/tracked", /tracked by Git/], ["tmp/linked", /holds a link/], ["tmp/linked/shared", /holds a link/], ["tmp/model", /editable source/],
    ["tmp/kept", /to be kept/], ["tmp/kept/take", /to be kept/], ["tmp/clone", /Git repository/],
  ];
  const results = remove(...cases.map(([path]) => join(game, path)));
  cases.forEach(([path, reason], index) => {
    assert.match(results[index].reason || "", reason, path);
    assert.ok(existsSync(join(game, path)), path);
  });
  assert.ok(existsSync(join(top, "shared/precious.txt")));
});
