#!/usr/bin/env node
// Pull (reuse) shared-library assets into a game/template asset source.
//
// Copies the asset file, optional preview, and license evidence into a local
// Pack Manifest. The library remains canonical through source_id/source_page.
//
// Dry-run by default; pass --apply to write.
//
// Assets are per-game or per-template: --to is the target assets dir (e.g.
// templates/template/assets or games/<game>/assets), NOT the repo root.
//   node ai_studio/assets/gallery/pull.mjs --ids kenney__desk__cc0-1-0 --to games/mygame/assets --apply
import { readFile, writeFile, mkdir, cp } from "node:fs/promises";
import { createHash } from "node:crypto";
import { existsSync, readFileSync, statSync } from "node:fs";
import { basename, dirname, join, relative, resolve, sep } from "node:path";
import { scanPackManifestSource } from "../manifests/ops.mjs";
import { decideLicense, isPublishable } from "../licenses/ops.mjs";
import { defaultLibrarySourceRoot } from "../sources/ops.mjs";
import { isMain } from "../../core_harness/tool_lib/cli.mjs";

const PULL_PACK = "library-pulls";

function relPosix(root, abs) {
  return relative(root, abs).replace(/\\/g, "/");
}

function resolvePullTarget(root, target) {
  const resolvedRoot = resolve(root);
  if (/^[A-Za-z]:[/\\]/.test(target) && !/^[A-Za-z]:[/\\]/.test(resolvedRoot)) {
    throw new Error("--to must stay inside the repository");
  }
  const full = resolve(resolvedRoot, target);
  if (full === resolvedRoot) {
    throw new Error("--to must be a game/template assets directory, not the repository root");
  }
  if (!full.startsWith(resolvedRoot + sep)) {
    throw new Error("--to must stay inside the repository");
  }
  return full;
}

function parseArgs(argv) {
  const a = { ids: "", library: defaultLibrarySourceRoot(process.cwd()), to: "", apply: false, overwrite: false };
  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    if (arg === "--apply") { a.apply = true; continue; }
    if (arg === "--overwrite") { a.overwrite = true; continue; }
    const next = argv[i + 1];
    if (next === undefined || next.startsWith("--")) throw new Error(`missing value for ${arg}`);
    i += 1;
    if (arg === "--ids") a.ids = next;
    else if (arg === "--library") a.library = next;
    else if (arg === "--to") a.to = next;
    else throw new Error(`unknown option: ${arg}`);
  }
  if (!a.ids) throw new Error("missing --ids (comma-separated library asset_id list)");
  if (!a.to) throw new Error("missing --to (the game/template assets dir, e.g. templates/template/assets or games/<game>/assets)");
  return a;
}

async function readJsonl(path) {
  if (!existsSync(path)) return [];
  const text = await readFile(path, "utf8");
  return text.split(/\r?\n/).map((line) => line.trim()).filter(Boolean).map((line) => JSON.parse(line));
}

async function writeJsonl(path, records) {
  await writeFile(path, records.map((record) => JSON.stringify(record)).join("\n") + "\n", "utf8");
}

async function ensurePack(packDir, restricted) {
  await mkdir(join(packDir, "files"), { recursive: true });
  await mkdir(join(packDir, "previews"), { recursive: true });
  await mkdir(join(packDir, "licenses"), { recursive: true });
  const packPath = join(packDir, "pack.json");
  if (!existsSync(packPath)) {
    await writeFile(packPath, JSON.stringify({
      pack: PULL_PACK,
      title: "Library Pulls",
      description: "Assets copied from the shared AI Studio asset library for local game/template use.",
      origin: "sourced",
      restricted: Boolean(restricted),
    }, null, 2), "utf8");
  }
}

// Pull copies one file, so a model that keeps its buffers or textures beside it would arrive broken.
function neighbourFiles(path) {
  if (!/\.(gltf|glb)$/i.test(path) || !statSync(path).isFile()) return [];
  const data = readFileSync(path);
  const binary = data.toString("latin1", 0, 4) === "glTF";
  const gltf = JSON.parse(binary ? data.toString("utf8", 20, 20 + data.readUInt32LE(12)) : data.toString("utf8"));
  return [...(gltf.buffers || []), ...(gltf.images || [])].map((part) => part.uri).filter((uri) => uri && !uri.startsWith("data:"));
}

function localRecord(record, resource, preview, ts) {
  const decision = decideLicense(record);
  return {
    asset_id: record.asset_id,
    title: record.title || record.asset_id,
    description: record.description || "",
    kind: record.kind || "",
    status: "accepted",
    origin: record.origin || "sourced",
    source_id: record.source_id || record.asset_id,
    source_page: record.source_page || "",
    provenance: record.provenance || `Studio asset library: ${record.asset_id}`,
    author_vendor: record.author_vendor || record.author || "",
    license: record.license || "",
    license_url: record.license_url || decision.licenseUrl || "",
    license_kind: record.license_kind || decision.licenseKind || "",
    attribution_required: record.attribution_required || (decision.attributionRequired ? "true" : "false"),
    notice_required: record.notice_required || (decision.noticeRequired ? "true" : "false"),
    credit_text: record.credit_text || "",
    commercial_use: record.commercial_use || "",
    modification_allowed: record.modification_allowed || "",
    redistribution_allowed: record.redistribution_allowed || "",
    publish: record.publish || "",
    resource,
    preview,
    tags: record.tags || [],
    genre: record.genre || [],
    style: record.style || [],
    pulled_at: ts,
  };
}

async function main() {
  const a = parseArgs(process.argv.slice(2));
  const library = resolve(a.library);
  const to = resolvePullTarget(process.cwd(), a.to);
  const want = new Set(a.ids.split(",").map((s) => s.trim()).filter(Boolean));
  const { records } = await scanPackManifestSource(library);
  const picks = records.filter((r) => want.has(r.asset_id));
  const missing = [...want].filter((id) => !picks.some((p) => p.asset_id === id));
  if (missing.length) throw new Error(`not in library: ${missing.join(", ")}`);

  const ts = new Date().toISOString();
  console.log(`pull ${picks.length} asset(s) -> ${to}  [${a.apply ? "APPLY" : "DRY-RUN"}]`);
  const written = [];
  for (const r of picks) {
    const publish = isPublishable(r);
    const packRoot = publish ? join(to, "packs") : join(to, "restricted", "packs");
    const packDir = join(packRoot, PULL_PACK);
    const assetsPath = join(packDir, "assets.jsonl");
    const fileName = basename(r.modelPath || r.resource || r.asset_id);
    const resource = `files/${r.asset_id}/${fileName}`;
    const preview = r.preview ? `previews/${r.asset_id}/${basename(r.preview)}` : "";
    const filesDst = join(packDir, "files", r.asset_id, fileName);
    const srcFile = r.modelPath && existsSync(r.modelPath)
      ? r.modelPath
      : r.resource
        ? join(library, r.resource)
        : "";
    const srcMissing = !srcFile || !existsSync(srcFile);
    const exists = existsSync(filesDst);
    console.log(`  ${r.asset_id}  (${r.kind})${publish ? "" : " [RESTRICTED]"}${exists ? " [exists]" : ""}${srcMissing ? " [MISSING SOURCE]" : ""} -> ${relPosix(to, filesDst)}`);
    if (exists && !a.overwrite) throw new Error(`already in game (pass --overwrite): ${r.asset_id}`);
    const neighbours = srcMissing ? [] : neighbourFiles(srcFile);
    if (neighbours.length) {
      throw new Error(`${r.asset_id} needs files beside it (${neighbours.join(", ")}): make one self-contained GLB from ${srcFile} first`);
    }
    if (!a.apply) continue;
    if (srcMissing) {
      throw new Error(`library file missing for ${r.asset_id}: ${srcFile || "(no resource recorded)"}`);
    }
    await ensurePack(packDir, !publish);
    await mkdir(dirname(filesDst), { recursive: true });
    await cp(srcFile, filesDst, { recursive: true, force: true });
    if (r.preview && existsSync(r.preview)) {
      const pdst = join(packDir, "previews", r.asset_id);
      await mkdir(pdst, { recursive: true });
      await cp(r.preview, join(pdst, basename(r.preview)), { force: true });
    }
    const existing = await readJsonl(assetsPath);
    const next = localRecord(r, resource, preview, ts);
    if (statSync(filesDst).isFile()) {
      const data = await readFile(filesDst);
      Object.assign(next, { sha256: createHash("sha256").update(data).digest("hex"), bytes: data.length });
    }
    const filtered = existing.filter((record) => record.asset_id !== next.asset_id);
    await writeJsonl(assetsPath, [...filtered, next]);
    written.push(r.asset_id);
  }
  console.log(a.apply ? `\nlinked ${written.length} asset(s) into ${to} (source_id set).` : `\ndry-run only - pass --apply to write.`);
}

if (isMain(import.meta.url)) {
  main().catch((e) => { console.error(e.message); process.exit(1); });
}

export { parseArgs, localRecord, resolvePullTarget };
