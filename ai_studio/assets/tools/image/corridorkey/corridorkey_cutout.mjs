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

// CorridorKey's shipped checkpoints key GREEN (and blue); GREEN works natively. This
// green test mirrors corridorkey_prep.py's rough_chroma_hint dominance rule EXACTLY (g - max(r,b) >
// 40 AND g > 110) so the op-level gate and the coarse AlphaHint agree on what "green" means (single
// source of the green definition; the two constants below are the only duplication, and are pinned
// to that file).
export const CK_GREEN_DOMINANCE = 40;
export const CK_GREEN_MIN = 110;
export function isCorridorKeyGreenKey(key) {
  if (!Array.isArray(key) || key.length < 3) return false;
  const [r, g, b] = key.map((value) => Number(value));
  return g - Math.max(r, b) > CK_GREEN_DOMINANCE && g > CK_GREEN_MIN;
}

// MAGENTA border-key test, via the hue180 shim (not a second CorridorKey checkpoint). Rule:
// (min(r,b) - g > 40 AND min(r,b) > 110) — the
// same dominance/floor pair as the green rule above, mirrored across the opposite channels (r,b
// dominant over g instead of g dominant over r,b).
export const CK_MAGENTA_DOMINANCE = 40;
export const CK_MAGENTA_MIN = 110;
export function isCorridorKeyMagentaKey(key) {
  if (!Array.isArray(key) || key.length < 3) return false;
  const [r, g, b] = key.map((value) => Number(value));
  return Math.min(r, b) - g > CK_MAGENTA_DOMINANCE && Math.min(r, b) > CK_MAGENTA_MIN;
}

// Classify the element's border key for CorridorKey: "green" (native checkpoint), "magenta" (hue180
// shim), or null (neither — a LOUD refusal, no silent fallback).
export function classifyCorridorKeyBorder(key) {
  if (isCorridorKeyGreenKey(key)) return "green";
  if (isCorridorKeyMagentaKey(key)) return "magenta";
  return null;
}

// LOUD refusal (before the ~15s GPU call) for a key CorridorKey cannot process: names the detected
// key and the methods to use instead — never a silent fringe. Returns the classification ("green" |
// "magenta") for the caller to route on.
export function assertCorridorKeySupportedKey(key) {
  const classified = classifyCorridorKeyBorder(key);
  if (classified) return classified;
  const [r, g, b] = Array.isArray(key) ? key : [];
  throw new Error(
    `corridorkey supports green screens natively and magenta via a hue180 shim — the border key of ` +
      `this image is rgb(${r}, ${g}, ${b}), which is neither. Use method "matte" (key_matte) for ` +
      `other flat keys, or generate.py --cut plates for a neutral background.`,
  );
}

// Estimate the element's flat-key colour the SAME way the auto router does: route_cutout.py returns
// the border-estimated key (lib/color.estimate_border_key — the one shared convention), through the
// warm repo-venv worker (no GPU, sub-second) — the cheap gate BEFORE the expensive neural call.
// `gate` labels the error with the METHOD that asked (corridorkey or vitmatte both gate through
// here) so a failure is never blamed on a method the caller did not request.
export async function estimateBorderKeyRgb(root, sourceAbs, gate = "corridorkey green gate") {
  const stdout = await runPython(root, [
    "ai_studio/assets/tools/image/route/route_cutout.py",
    "--image",
    sourceAbs,
    "--json",
  ]);
  const line = String(stdout).trim().split(/\r?\n/).filter(Boolean).pop();
  let decision;
  try {
    decision = JSON.parse(line);
  } catch (error) {
    throw new Error(`${gate}: could not parse route_cutout output (${error.message}): ${stdout}`);
  }
  const key = decision && decision.key;
  if (!Array.isArray(key) || key.length < 3) {
    throw new Error(`${gate}: route_cutout returned no border key`);
  }
  return [Number(key[0]), Number(key[1]), Number(key[2])];
}

// Whole-frame only. `sourceAbs` -> straight RGBA at `outAbs`; returns the run report.
export async function defaultCorridorKeyInvoke(root, { sourceAbs, outAbs }) {
  const key = await estimateBorderKeyRgb(root, sourceAbs);
  const magenta = assertCorridorKeySupportedKey(key) === "magenta";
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
      schema: "ai_studio.canvas.alpha_cutout_report.v1",
      method: "corridorkey",
      tool: "corridorkey",
      key_color: key,
      screen_color: "green",
      ...(magenta ? { shim: "hue180" } : {}),
      commit: ck.commit,
      license: ck.license,
      settings: ck.settings,
      wall_seconds: ck.wall_seconds,
      per_frame_seconds: ck.per_frame_seconds,
      region_count: 0,
      regions: [{ id: "*element*", method: "corridorkey", routed: "corridorkey", key }],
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
  const { key_color, shim, commit, license, settings, wall_seconds } = await defaultCorridorKeyInvoke(REPO_ROOT, { sourceAbs, outAbs });
  const report = { schema: "ai_studio.corridorkey_cutout.v1", tool: "corridorkey", key: key_color, shim, commit, license, settings, wall_seconds };
  writeFileSync(`${outAbs}.matte.json`, `${JSON.stringify(report, null, 2)}\n`);
  console.log(`OK ${args.out} key=${key_color.join(",")} ${wall_seconds.toFixed(0)}s`);
}

if (process.argv[1] && fileURLToPath(import.meta.url) === resolve(process.argv[1])) {
  main().catch((error) => {
    console.error(`corridorkey_cutout: ${error.message}`);
    process.exit(1);
  });
}
