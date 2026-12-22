#!/usr/bin/env node
// Cut one image off a flat green or magenta background with CorridorKey (neural, GPU),
// keeping glow and other soft edges that the key matte loses.
//
//   node corridorkey_cutout.mjs --image <in.png> --out <out.png> [--force]
//
// Writes <out> (straight RGBA) and <out>.matte.json. Licence: see ../../video/matte/matte.mjs.
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

import { REPO_ROOT, parseArgs } from "../../video/_lib.mjs";
import { runCorridorKey } from "../../video/matte/matte.mjs";
import { runPython } from "../_bridge/bridge.mjs";

const HUE_SHIFT = "ai_studio/assets/tools/image/corridorkey/hue_shift.py";

// Same dominance rule as corridorkey_prep.py's rough_chroma_hint, so this check and the coarse
// alpha hint agree on what "green" means. Magenta mirrors it across the opposite channels.
const DOMINANCE = 40;
const FLOOR = 110;

export function isCorridorKeyGreenKey(key) {
  if (!Array.isArray(key) || key.length < 3) return false;
  const [r, g, b] = key.map(Number);
  return g - Math.max(r, b) > DOMINANCE && g > FLOOR;
}

export function isCorridorKeyMagentaKey(key) {
  if (!Array.isArray(key) || key.length < 3) return false;
  const [r, g, b] = key.map(Number);
  return Math.min(r, b) - g > DOMINANCE && Math.min(r, b) > FLOOR;
}

async function borderKey(root, sourceAbs) {
  const stdout = await runPython(root, ["ai_studio/assets/tools/image/route/route_cutout.py", "--image", sourceAbs, "--json"]);
  return JSON.parse(String(stdout).trim().split("\n").pop()).key.map(Number);
}

// Whole-frame only. `sourceAbs` -> straight RGBA at `outAbs`; returns the run report.
async function cutOut(root, { sourceAbs, outAbs }) {
  const key = await borderKey(root, sourceAbs);
  const magenta = isCorridorKeyMagentaKey(key);
  // Refused before the slow model load.
  if (!magenta && !isCorridorKeyGreenKey(key)) {
    throw new Error(`the background is rgb(${key.join(", ")}), neither green nor magenta: use alpha_matte, or generate.py --cut plates`);
  }
  const workDir = mkdtempSync(join(tmpdir(), "nt-corridorkey-"));
  const transfer = (from, to) =>
    magenta ? runPython(root, [HUE_SHIFT, "--image", from, "--out", to]) : copyFileSync(from, to);
  try {
    const framesDir = join(workDir, "frames");
    const outDir = join(workDir, "matte");
    mkdirSync(framesDir, { recursive: true });
    await transfer(sourceAbs, join(framesDir, "frame_000.png"));
    const { report: ck } = await runCorridorKey({ root, framesDir, outDir, runDir: workDir, screenColor: "green" });
    // Each run stages its own shot inside the CorridorKey install; nothing reads it afterwards.
    rmSync(ck.shot_dir, { recursive: true, force: true });
    const outFrame = join(outDir, "frame_000.png");
    if (!existsSync(outFrame)) throw new Error(`CorridorKey produced no RGBA frame at ${outFrame}`);
    await transfer(outFrame, outAbs);
    return {
      schema: "ai_studio.corridorkey_cutout.v1",
      tool: "corridorkey",
      key,
      ...(magenta ? { shim: "hue180" } : {}),
      commit: ck.commit,
      license: ck.license,
      settings: ck.settings,
      wall_seconds: ck.wall_seconds,
    };
  } finally {
    rmSync(workDir, { recursive: true, force: true });
  }
}

async function main() {
  const args = parseArgs(process.argv.slice(2));
  if (!args.image || !args.out) throw new Error("usage: corridorkey_cutout.mjs --image <in.png> --out <out.png> [--force]");
  const sourceAbs = resolve(args.image);
  const outAbs = resolve(args.out);
  if (!existsSync(sourceAbs)) throw new Error(`image not found: ${sourceAbs}`);
  if (existsSync(outAbs) && !args.force) throw new Error(`${outAbs} exists; pass --force to replace it`);
  mkdirSync(dirname(outAbs), { recursive: true });
  const report = await cutOut(REPO_ROOT, { sourceAbs, outAbs });
  writeFileSync(`${outAbs}.matte.json`, `${JSON.stringify(report, null, 2)}\n`);
  console.log(`OK ${args.out} key=${report.key.join(",")} ${report.wall_seconds.toFixed(0)}s`);
}

if (process.argv[1] && fileURLToPath(import.meta.url) === resolve(process.argv[1])) {
  main().catch((error) => {
    console.error(`corridorkey_cutout: ${error.message}`);
    process.exit(1);
  });
}
