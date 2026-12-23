import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, rmSync, symlinkSync, utimesSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import test from "node:test";

import { draftRoots, planDrafts, removeDrafts } from "../clean_drafts.mjs";

const DAY = 24 * 60 * 60 * 1000;

function write(root, path, ageDays = 0) {
  const file = join(root, path);
  mkdirSync(dirname(file), { recursive: true });
  writeFileSync(file, "draft");
  const time = new Date(Date.now() - ageDays * DAY);
  utimesSync(file, time, time);
}

test("only untouched drafts nobody refers to are deleted", (t) => {
  const studio = mkdtempSync(join(tmpdir(), "clean-drafts-"));
  t.after(() => rmSync(studio, { recursive: true, force: true }));
  const game = join(studio, "games", "private", "demo");
  write(game, "game.json");
  writeFileSync(join(game, ".gitignore"), "tmp/\nbuild/\n");
  writeFileSync(join(game, "notes.md"), "The accepted take is tmp/accepted.\n");
  write(game, "tmp/tracked/a.txt", 30);
  for (const args of [["init", "-q"], ["add", "."], ["add", "-f", "tmp/tracked/a.txt"]]) execFileSync("git", args, { cwd: game, stdio: "ignore" });
  write(studio, "shared/precious.txt", 30);
  write(game, "tmp/old/a.png", 30);
  write(game, "tmp/old/deep/b.png", 30);
  write(game, "tmp/loose.log", 30);
  write(game, "tmp/half-old/a.png", 30);
  write(game, "tmp/half-old/b.png", 1);
  write(game, "tmp/accepted/a.mp4", 30);
  write(game, "tmp/kept/.keep", 30);
  write(game, "tmp/linked/a.png", 30);
  write(game, "tmp/model/lamp.blend", 30);
  symlinkSync(join(studio, "shared"), join(game, "tmp/linked/shared"), "junction");
  write(game, "build/old/game.exe", 30);
  write(game, "assets/hero.glb", 30);

  const [own, root] = draftRoots(studio, join(studio, "workspaces"));
  assert.deepEqual([own.path, root.path], [studio, game], "the Studio's own drafts are listed beside the games'");
  // Files made by this test were born today; their written age is what counts here.
  const later = Date.now() + 20 * DAY;
  assert.equal(planDrafts(root, { days: 14 }).entries.filter((entry) => !entry.kept).length, 0, "a file created today is not old, whatever its written time");
  write(game, "tmp/half-old/b.png", -20);
  const plan = planDrafts(root, { days: 14, now: later });
  assert.deepEqual(Object.fromEntries(plan.entries.map((entry) => [entry.id, entry.kept])), {
    "tmp/accepted": "named in the repository",
    "tmp/half-old": "recent",
    "tmp/kept": "holds .keep",
    "tmp/linked": "holds a link",
    "tmp/loose.log": null,
    "tmp/model": "holds editable sources",
    "tmp/old": null,
    "tmp/tracked": "tracked by Git",
    "build/old": null,
  });

  assert.deepEqual(removeDrafts(plan, { now: later }).failed, []);
  for (const gone of ["tmp/old", "tmp/loose.log", "build/old"]) assert.equal(existsSync(join(game, gone)), false, gone);
  for (const kept of ["tmp/accepted/a.mp4", "tmp/half-old/a.png", "tmp/linked/a.png", "tmp/tracked/a.txt", "assets/hero.glb"]) assert.equal(existsSync(join(game, kept)), true, kept);
  assert.equal(existsSync(join(studio, "shared/precious.txt")), true);
});
