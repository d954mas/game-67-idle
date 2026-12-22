import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { DatabaseSync } from "node:sqlite";
import test from "node:test";
import {
  assetIndexPath,
  ensureAssetIndex,
  listIndexedPacks,
  queryIndexedAssets,
  rebuildAssetIndex,
  refreshAssetIndex,
  reindexAssetRecord,
  resolveIndexedModel,
} from "../ops.mjs";

function writeJson(path, data) {
  writeFileSync(path, JSON.stringify(data, null, 2), "utf8");
}

function writeJsonl(path, records) {
  writeFileSync(path, records.map((record) => JSON.stringify(record)).join("\n") + "\n", "utf8");
}

function sha256Text(value) {
  return createHash("sha256").update(value).digest("hex");
}

function tempLibrary() {
  const root = mkdtempSync(join(tmpdir(), "asset-index-"));
  const library = join(root, "library");
  const packDir = join(library, "packs", "furniture");
  mkdirSync(join(packDir, "files", "kenney__red-sofa__cc0"), { recursive: true });
  mkdirSync(join(packDir, "files", "kenney__blue-chair__cc0"), { recursive: true });
  mkdirSync(join(packDir, "previews", "kenney__red-sofa__cc0"), { recursive: true });
  mkdirSync(join(packDir, "previews", "kenney__blue-chair__cc0"), { recursive: true });
  writeFileSync(join(packDir, "files", "kenney__red-sofa__cc0", "sofa.glb"), "glb", "utf8");
  writeFileSync(join(packDir, "files", "kenney__blue-chair__cc0", "chair.glb"), "glb", "utf8");
  writeFileSync(join(packDir, "previews", "kenney__red-sofa__cc0", "preview.webp"), "webp", "utf8");
  writeFileSync(join(packDir, "previews", "kenney__blue-chair__cc0", "preview.webp"), "webp", "utf8");
  writeJson(join(packDir, "pack.json"), {
    pack: "furniture",
    title: "Furniture Pack",
    source: "Kenney",
    kind: "model",
    license: "CC0",
    origin: "sourced",
    genre: ["cozy"],
    style: ["low-poly"],
    tags: ["furniture", "interior"],
    description: "Reusable furniture pack.",
  });
  writeJsonl(join(packDir, "assets.jsonl"), [
    {
      asset_id: "kenney__red-sofa__cc0",
      title: "Red Sofa",
      description: "Cozy red sofa for room scenes.",
      kind: "model",
      resource: "files/kenney__red-sofa__cc0/sofa.glb",
      preview: "previews/kenney__red-sofa__cc0/preview.webp",
      tags: ["sofa", "furniture"],
    },
    {
      asset_id: "kenney__blue-chair__cc0",
      title: "Blue Chair",
      description: "Chair prop.",
      kind: "model",
      resource: "files/kenney__blue-chair__cc0/chair.glb",
      preview: "previews/kenney__blue-chair__cc0/preview.webp",
      tags: ["chair", "furniture"],
    },
  ]);
  return { root, library };
}

function source(library) {
  return { id: "global-library", type: "library", label: "All Assets", path: library };
}

function scanSource(path) {
  return { id: "template", type: "template", label: "Template", path };
}

test("cold viewer queries share the database created by the initial scan", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const [initial, viewer, packs] = await Promise.all([
    rebuildAssetIndex(root, source(library)),
    ensureAssetIndex(root, source(library)),
    listIndexedPacks(root, source(library)),
  ]);
  assert.equal(initial.rebuiltAt, viewer.rebuiltAt);
  assert.equal(packs.length, 1);
  assert.equal(packs[0].count, initial.assetCount);
});

test("a rebuild keeps the old index readable until the new one is complete", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const src = source(library);
  await rebuildAssetIndex(root, src);
  // Another process: it knows nothing of the rebuild running here.
  const reader = new DatabaseSync(assetIndexPath(root, src), { readOnly: true });
  const names = () => reader.prepare("SELECT title FROM assets ORDER BY title").all().map((row) => row.title);
  const seen = [];
  const timer = setInterval(() => seen.push(names().length), 1);
  await rebuildAssetIndex(root, src);
  clearInterval(timer);
  assert.deepEqual(names(), ["Blue Chair", "Red Sofa"]);
  reader.close();
  assert.ok(seen.every((count) => count === 2), String(seen));
});

test("a queued read rechecks the source behind a reused library ID", async (t) => {
  const { root, library } = tempLibrary();
  const empty = join(root, "empty");
  mkdirSync(join(empty, "packs"), { recursive: true });
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const [initial, next] = await Promise.all([
    rebuildAssetIndex(root, source(library)),
    ensureAssetIndex(root, source(empty)),
  ]);
  assert.ok(initial.assetCount > 0);
  assert.equal(next.assetCount, 0);
});

test("rebuildAssetIndex persists pack manifest assets and pack summaries", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));

  const result = await rebuildAssetIndex(root, source(library));

  assert.equal(result.assetCount, 2);
  assert.equal(existsSync(assetIndexPath(root, source(library))), true);

  const packs = await listIndexedPacks(root, source(library));
  assert.equal(packs.length, 1);
  assert.equal(packs[0].pack, "furniture");
  assert.equal(packs[0].count, 2);
  assert.equal(packs[0].covers.length, 2);
});

test("rebuildAssetIndex reports a missing manifest preview without a thumbnail", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const packDir = join(library, "packs", "furniture");
  writeJsonl(join(packDir, "assets.jsonl"), [{
    asset_id: "kenney__red-sofa__cc0",
    title: "Red Sofa",
    kind: "model",
    resource: "files/kenney__red-sofa__cc0/sofa.glb",
    preview: "previews/kenney__red-sofa__cc0/missing.webp",
  }]);

  await rebuildAssetIndex(root, source(library));
  const page = await queryIndexedAssets(root, source(library), { q: "sofa", offset: 0, limit: 24 });

  assert.equal(page.total, 1);
  assert.equal(page.assets[0].previewStatus, "missing");
  assert.equal(page.assets[0].thumb, "");
});

test("audio assets expose a playable source-relative file and other kinds do not", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const packDir = join(library, "packs", "sfx");
  mkdirSync(join(packDir, "files"), { recursive: true });
  writeFileSync(join(packDir, "files", "click.wav"), "wav", "utf8");
  writeJson(join(packDir, "pack.json"), { pack: "sfx", kind: "audio", license: "CC0", origin: "sourced" });
  writeJsonl(join(packDir, "assets.jsonl"), [{ asset_id: "sfx__click", title: "Click", kind: "audio", resource: "files/click.wav" }]);

  await rebuildAssetIndex(root, source(library));
  const audio = await queryIndexedAssets(root, source(library), { q: "click", offset: 0, limit: 24 });
  const model = await queryIndexedAssets(root, source(library), { q: "sofa", offset: 0, limit: 24 });

  assert.equal(audio.assets[0].audio, "lib/packs/sfx/files/click.wav");
  assert.equal(model.assets[0].audio, "");
});

test("reindexAssetRecord picks up an edited row without a rebuild", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const src = source(library);
  await rebuildAssetIndex(root, src);
  writeJsonl(join(library, "packs", "furniture", "assets.jsonl"), [
    { asset_id: "kenney__red-sofa__cc0", title: "Red Sofa (velvet)", kind: "model", resource: "files/kenney__red-sofa__cc0/sofa.glb", tags: ["velvet"] },
    { asset_id: "kenney__blue-chair__cc0", title: "Blue Chair", kind: "model", resource: "files/kenney__blue-chair__cc0/chair.glb", tags: ["chair", "furniture"] },
  ]);

  const result = await reindexAssetRecord(root, src, "kenney__red-sofa__cc0");

  assert.equal(result.title, "Red Sofa (velvet)");
  assert.deepEqual(result.tags.sort(), ["furniture", "interior", "velvet"]);
  const page = await queryIndexedAssets(root, src, { q: "velvet", offset: 0, limit: 24 });
  assert.deepEqual(page.assets.map((asset) => asset.id), ["kenney__red-sofa__cc0"]);
  assert.equal(page.assets[0].name, "Red Sofa (velvet)");
  const facets = (await queryIndexedAssets(root, src, { offset: 0, limit: 24 })).facets.tags;
  const count = (value) => facets.find((row) => row.value === value)?.count || 0;
  assert.equal(count("sofa"), 0, "a tag nobody carries leaves the facet list");
  assert.equal(count("velvet"), 1);
  assert.equal(count("furniture"), 2, "pack tags stay counted once per asset");
  await assert.rejects(reindexAssetRecord(root, src, "missing"), /not indexed/);
});

test("refreshAssetIndex skips full rebuild when the source signature is unchanged", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const src = source(library);

  await rebuildAssetIndex(root, src);
  const unchanged = await refreshAssetIndex(root, src);
  assert.equal(unchanged.unchanged, true);
  assert.equal(unchanged.assetCount, 2);

  const packDir = join(library, "packs", "furniture");
  mkdirSync(join(packDir, "files", "kenney__green-table__cc0"), { recursive: true });
  writeFileSync(join(packDir, "files", "kenney__green-table__cc0", "table.glb"), "glb", "utf8");
  writeJsonl(join(packDir, "assets.jsonl"), [
    {
      asset_id: "kenney__red-sofa__cc0",
      title: "Red Sofa",
      description: "Cozy red sofa for room scenes.",
      kind: "model",
      resource: "files/kenney__red-sofa__cc0/sofa.glb",
      preview: "previews/kenney__red-sofa__cc0/preview.webp",
      tags: ["sofa", "furniture"],
    },
    {
      asset_id: "kenney__blue-chair__cc0",
      title: "Blue Chair",
      description: "Chair prop.",
      kind: "model",
      resource: "files/kenney__blue-chair__cc0/chair.glb",
      preview: "previews/kenney__blue-chair__cc0/preview.webp",
      tags: ["chair", "furniture"],
    },
    {
      asset_id: "kenney__green-table__cc0",
      title: "Green Table",
      description: "Table prop.",
      kind: "model",
      resource: "files/kenney__green-table__cc0/table.glb",
      tags: ["table", "furniture"],
    },
  ]);

  const rebuilt = await refreshAssetIndex(root, src);
  assert.equal(Boolean(rebuilt.unchanged), false);
  assert.equal(rebuilt.assetCount, 3);
});

test("queryIndexedAssets supports paging, search, filters, facets, and model lookup", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));
  await rebuildAssetIndex(root, source(library));

  const page = await queryIndexedAssets(root, source(library), {
    q: "sofa",
    filters: { kind: ["model"] },
    offset: 0,
    limit: 24,
  });

  assert.equal(page.total, 1);
  assert.equal(page.assets[0].id, "kenney__red-sofa__cc0");
  assert.equal(page.assets[0].thumb, "lib/packs/furniture/previews/kenney__red-sofa__cc0/preview.webp");
  assert.ok(page.facets.kind.some((facet) => facet.value === "model" && facet.count === 1));
  assert.ok(page.facets.tags.some((facet) => facet.value === "sofa" && facet.count === 1));

  const model = await resolveIndexedModel(root, source(library), "kenney__red-sofa__cc0");
  assert.equal(model.model, "lib/packs/furniture/files/kenney__red-sofa__cc0/sofa.glb");
});

test("queryIndexedAssets falls back to partial matches, the best one first", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));
  await rebuildAssetIndex(root, source(library));
  const search = (q) => queryIndexedAssets(root, source(library), { q, sort: "relevance", filters: { kind: ["model"] }, limit: 24 });

  const exact = await search("red sofa");
  assert.deepEqual([exact.match, exact.assets.map((asset) => asset.name)], ["all", ["Red Sofa"]]);
  const partial = await search("velvet sofa furniture");
  assert.deepEqual([partial.match, partial.assets.map((asset) => asset.name)], ["any", ["Red Sofa", "Blue Chair"]]);
  assert.equal((await search("velvet")).total, 0);
});

test("queryIndexedAssets returns global facets and narrowed facets", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));
  await rebuildAssetIndex(root, source(library));

  const all = await queryIndexedAssets(root, source(library), { offset: 0, limit: 24 });
  assert.equal(all.total, 2);
  assert.ok(all.facets.tags.some((facet) => facet.value === "furniture" && facet.count === 2));
  assert.ok(all.facets.tags.some((facet) => facet.value === "sofa" && facet.count === 1));
  assert.ok(all.facets.tags.some((facet) => facet.value === "chair" && facet.count === 1));

  const filtered = await queryIndexedAssets(root, source(library), {
    q: "sofa",
    offset: 0,
    limit: 24,
  });
  assert.equal(filtered.total, 1);
  assert.ok(filtered.facets.tags.some((facet) => facet.value === "sofa" && facet.count === 1));
  assert.equal(filtered.facets.tags.some((facet) => facet.value === "chair"), false);
});

test("queryIndexedAssets resolves secondary pack memberships", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const showcaseDir = join(library, "packs", "showcase");
  mkdirSync(showcaseDir, { recursive: true });
  writeJson(join(showcaseDir, "pack.json"), {
    pack: "showcase",
    title: "Showcase Pack",
    source: "Kenney",
    kind: "model",
    license: "CC0",
    origin: "sourced",
    tags: ["showcase"],
  });
  writeJsonl(join(showcaseDir, "assets.jsonl"), []);
  writeJsonl(join(library, "packs", "furniture", "assets.jsonl"), [
    {
      asset_id: "kenney__red-sofa__cc0",
      title: "Red Sofa",
      description: "Cozy red sofa for room scenes.",
      kind: "model",
      resource: "files/kenney__red-sofa__cc0/sofa.glb",
      preview: "previews/kenney__red-sofa__cc0/preview.webp",
      packs: ["furniture", "showcase"],
      tags: ["sofa", "furniture"],
    },
    {
      asset_id: "kenney__blue-chair__cc0",
      title: "Blue Chair",
      description: "Chair prop.",
      kind: "model",
      resource: "files/kenney__blue-chair__cc0/chair.glb",
      preview: "previews/kenney__blue-chair__cc0/preview.webp",
      tags: ["chair", "furniture"],
    },
  ]);

  await rebuildAssetIndex(root, source(library));
  const packs = await listIndexedPacks(root, source(library));
  const showcase = packs.find((pack) => pack.pack === "showcase");
  assert.equal(showcase.count, 1);

  const page = await queryIndexedAssets(root, source(library), { pack: "showcase", offset: 0, limit: 24 });
  assert.equal(page.total, 1);
  assert.equal(page.assets[0].id, "kenney__red-sofa__cc0");
  assert.equal(page.assets[0].pack, "showcase");
  assert.equal(page.assets[0].primaryPack, "furniture");
  assert.deepEqual(page.assets[0].packs, ["furniture", "showcase"]);
  assert.ok(page.facets.pack.some((facet) => facet.value === "showcase" && facet.count === 1));
});

test("rebuildAssetIndex keeps unregistered files visible for manifest library sources", async (t) => {
  const { root, library } = tempLibrary();
  t.after(() => rmSync(root, { recursive: true, force: true }));
  mkdirSync(join(library, "packs", "furniture", "files", "loose-asset"), { recursive: true });
  writeFileSync(join(library, "packs", "furniture", "files", "loose-asset", "loose-crate.glb"), "glb", "utf8");

  const result = await rebuildAssetIndex(root, source(library));
  assert.equal(result.assetCount, 3);

  const page = await queryIndexedAssets(root, source(library), { q: "loose-crate", offset: 0, limit: 24 });
  assert.equal(page.total, 1);
  assert.equal(page.assets[0].origin, "unregistered");
  assert.equal(page.assets[0].license, "unknown");
  assert.ok(page.assets[0].tags.includes("unregistered"));
});

test("rebuildAssetIndex marks raw folder scan files as unregistered", async (t) => {
  const root = mkdtempSync(join(tmpdir(), "asset-index-raw-unregistered-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const assets = join(root, "template", "assets");
  mkdirSync(join(assets, "ui"), { recursive: true });
  writeFileSync(join(assets, "ui", "button.png"), "png", "utf8");

  const src = scanSource(assets);
  await rebuildAssetIndex(root, src);
  const page = await queryIndexedAssets(root, src, { q: "button", offset: 0, limit: 24 });
  assert.equal(page.total, 1);
  assert.equal(page.assets[0].origin, "unregistered");
});

test("rebuildAssetIndex indexes folder scan sources with the same query API", async (t) => {
  const root = mkdtempSync(join(tmpdir(), "asset-index-scan-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const assets = join(root, "template", "assets");
  mkdirSync(join(assets, "models"), { recursive: true });
  mkdirSync(join(assets, "ui"), { recursive: true });
  writeFileSync(join(assets, "models", "robot.glb"), "glb", "utf8");
  writeFileSync(join(assets, "ui", "button.png"), "png", "utf8");

  const src = scanSource(assets);
  const result = await rebuildAssetIndex(root, src);
  assert.equal(result.assetCount, 2);
  assert.equal(existsSync(assetIndexPath(root, src)), true);

  const page = await queryIndexedAssets(root, src, { q: "robot", offset: 0, limit: 24 });
  assert.equal(page.total, 1);
  assert.equal(page.assets[0].kind, "model");

  const model = await resolveIndexedModel(root, src, "models__robot.glb");
  assert.equal(model.model, "lib/models/robot.glb");
});

test("raw unregistered files outside the repo use source-relative paths", async (t) => {
  const root = mkdtempSync(join(tmpdir(), "asset-index-repo-root-"));
  const external = mkdtempSync(join(tmpdir(), "asset-index-external-source-"));
  t.after(() => {
    rmSync(root, { recursive: true, force: true });
    rmSync(external, { recursive: true, force: true });
  });
  mkdirSync(join(external, "_incoming", "sample"), { recursive: true });
  writeFileSync(join(external, "_incoming", "sample", "Box.glb"), "glb", "utf8");

  const src = { id: "external-library", type: "library", label: "External", path: external };
  await rebuildAssetIndex(root, src);
  const page = await queryIndexedAssets(root, src, { q: "Box", offset: 0, limit: 24 });

  assert.equal(page.total, 1);
  assert.equal(page.assets[0].id, "_incoming__sample__Box.glb");
  assert.equal(page.assets[0].relpath, "_incoming/sample/Box.glb");
  const model = await resolveIndexedModel(root, src, "_incoming__sample__Box.glb");
  assert.equal(model.model, "lib/_incoming/sample/Box.glb");
});

test("accepted incoming candidates are not indexed as unregistered duplicates", async (t) => {
  const root = mkdtempSync(join(tmpdir(), "asset-index-accepted-incoming-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const library = join(root, "library");
  const packDir = join(library, "packs", "sample-model");
  const incomingDir = join(library, "_incoming", "khronos", "box-glb");
  const acceptedDir = join(library, "_accepted", "old-source", "old-slug");
  mkdirSync(join(packDir, "files", "khronos__box-glb__cc-by-4-0"), { recursive: true });
  mkdirSync(incomingDir, { recursive: true });
  mkdirSync(acceptedDir, { recursive: true });
  const bytes = "same glb bytes";
  const hash = sha256Text(bytes);
  writeFileSync(join(packDir, "files", "khronos__box-glb__cc-by-4-0", "Box.glb"), bytes, "utf8");
  writeFileSync(join(incomingDir, "Box.glb"), bytes, "utf8");
  writeFileSync(join(acceptedDir, "old.glb"), "accepted audit bytes", "utf8");
  writeJson(join(incomingDir, "intake.json"), {
    status: "incoming",
    source: "khronos",
    slug: "box-glb",
    files: [{ path: "Box.glb", sha256: hash }],
  });
  writeJson(join(packDir, "pack.json"), {
    pack: "sample-model",
    title: "Sample Model",
    source: "khronos",
    kind: "model",
    license: "CC-BY-4.0",
    origin: "sourced",
  });
  writeJsonl(join(packDir, "assets.jsonl"), [{
    asset_id: "khronos__box-glb__cc-by-4-0",
    title: "Khronos Box GLB",
    kind: "model",
    resource: "files/khronos__box-glb__cc-by-4-0/Box.glb",
    license: "CC-BY-4.0",
    origin: "sourced",
  }]);

  const src = source(library);
  const result = await rebuildAssetIndex(root, src);
  assert.equal(result.assetCount, 1);

  const unregistered = await queryIndexedAssets(root, src, { filters: { origin: ["unregistered"] }, offset: 0, limit: 24 });
  assert.equal(unregistered.total, 0);
  const page = await queryIndexedAssets(root, src, { q: "Khronos", offset: 0, limit: 24 });
  assert.equal(page.total, 1);
  assert.equal(page.assets[0].id, "khronos__box-glb__cc-by-4-0");
});

test("rebuildAssetIndex prefers pack manifests over raw folder scans", async (t) => {
  const root = mkdtempSync(join(tmpdir(), "asset-index-manifest-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const assets = join(root, "template", "assets");
  const packDir = join(assets, "packs", "starter-props");
  mkdirSync(join(packDir, "files"), { recursive: true });
  mkdirSync(join(packDir, "previews"), { recursive: true });
  writeFileSync(join(packDir, "files", "crate.glb"), "glb", "utf8");
  writeFileSync(join(packDir, "previews", "crate.webp"), "webp", "utf8");
  writeFileSync(join(packDir, "pack.json"), JSON.stringify({
    pack: "starter-props",
    title: "Starter Props",
    source: "local",
    kind: "model",
    origin: "mine",
    license: "CC0",
    tags: ["starter"],
  }, null, 2), "utf8");
  writeFileSync(join(packDir, "assets.jsonl"), JSON.stringify({
    asset_id: "starter__crate__cc0",
    title: "Crate",
    description: "Reusable wooden crate.",
    kind: "model",
    resource: "files/crate.glb",
    preview: "previews/crate.webp",
    tags: ["crate"],
  }) + "\n", "utf8");

  const src = scanSource(assets);
  const result = await rebuildAssetIndex(root, src);
  assert.equal(result.assetCount, 1);
  assert.equal(result.packCount, 1);

  const packs = await listIndexedPacks(root, src);
  assert.equal(packs.length, 1);
  assert.equal(packs[0].pack, "starter-props");
  assert.equal(packs[0].count, 1);

  const page = await queryIndexedAssets(root, src, { q: "crate", offset: 0, limit: 24 });
  assert.equal(page.total, 1);
  assert.equal(page.assets[0].id, "starter__crate__cc0");
  assert.equal(page.assets[0].thumb, "lib/packs/starter-props/previews/crate.webp");

  const model = await resolveIndexedModel(root, src, "starter__crate__cc0");
  assert.equal(model.model, "lib/packs/starter-props/files/crate.glb");
});

test("rebuildAssetIndex prefers pack manifests for library sources", async (t) => {
  const root = mkdtempSync(join(tmpdir(), "asset-index-library-manifest-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const library = join(root, "library");
  const packDir = join(library, "packs", "starter-props");
  mkdirSync(join(packDir, "files"), { recursive: true });
  writeFileSync(join(packDir, "files", "crate.glb"), "glb", "utf8");
  writeFileSync(join(packDir, "pack.json"), JSON.stringify({
    pack: "starter-props",
    title: "Starter Props",
    kind: "model",
    origin: "mine",
    license: "CC0",
  }, null, 2), "utf8");
  writeFileSync(join(packDir, "assets.jsonl"), JSON.stringify({
    asset_id: "starter__crate__cc0",
    title: "Crate",
    kind: "model",
    resource: "files/crate.glb",
  }) + "\n", "utf8");

  const src = source(library);
  const result = await rebuildAssetIndex(root, src);
  assert.equal(result.assetCount, 1);
  assert.equal(result.packCount, 1);

  const page = await queryIndexedAssets(root, src, { q: "crate", offset: 0, limit: 24 });
  assert.equal(page.total, 1);
  assert.equal(page.assets[0].id, "starter__crate__cc0");
  assert.equal(page.assets[0].origin, "mine");
});

test("refreshAssetIndex rebuilds when pack manifest metadata changes", async (t) => {
  const root = mkdtempSync(join(tmpdir(), "asset-index-manifest-refresh-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const assets = join(root, "template", "assets");
  const packDir = join(assets, "packs", "starter-props");
  const assetsJsonl = join(packDir, "assets.jsonl");
  mkdirSync(join(packDir, "files"), { recursive: true });
  writeFileSync(join(packDir, "files", "crate.glb"), "glb", "utf8");
  writeFileSync(join(packDir, "pack.json"), JSON.stringify({
    pack: "starter-props",
    title: "Starter Props",
    kind: "model",
    origin: "mine",
    license: "CC0",
  }, null, 2), "utf8");
  writeFileSync(assetsJsonl, JSON.stringify({
    asset_id: "starter__crate__cc0",
    title: "Crate",
    kind: "model",
    resource: "files/crate.glb",
  }) + "\n", "utf8");

  const src = scanSource(assets);
  await rebuildAssetIndex(root, src);
  assert.equal((await queryIndexedAssets(root, src, { q: "big", offset: 0, limit: 24 })).total, 0);

  writeFileSync(assetsJsonl, JSON.stringify({
    asset_id: "starter__crate__cc0",
    title: "Big Crate",
    kind: "model",
    resource: "files/crate.glb",
  }) + "\n", "utf8");

  const refreshed = await refreshAssetIndex(root, src);
  assert.equal(Boolean(refreshed.unchanged), false);
  assert.ok(refreshed.snapshotDiff.changed.some((file) => file.rel === "packs/starter-props/assets.jsonl"));
  assert.equal((await queryIndexedAssets(root, src, { q: "big", offset: 0, limit: 24 })).total, 1);
});

test("rebuildAssetIndex keeps unregistered files visible for manifest sources", async (t) => {
  const root = mkdtempSync(join(tmpdir(), "asset-index-unregistered-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const assets = join(root, "template", "assets");
  const packDir = join(assets, "packs", "starter-props");
  mkdirSync(join(packDir, "files"), { recursive: true });
  writeFileSync(join(packDir, "files", "crate.glb"), "glb", "utf8");
  writeFileSync(join(packDir, "files", "forgotten.png"), "png", "utf8");
  writeFileSync(join(packDir, "pack.json"), JSON.stringify({
    pack: "starter-props",
    title: "Starter Props",
    kind: "model",
    origin: "mine",
    license: "CC0",
  }, null, 2), "utf8");
  writeFileSync(join(packDir, "assets.jsonl"), JSON.stringify({
    asset_id: "starter__crate__cc0",
    title: "Crate",
    kind: "model",
    resource: "files/crate.glb",
  }) + "\n", "utf8");

  const src = scanSource(assets);
  const result = await rebuildAssetIndex(root, src);
  assert.equal(result.assetCount, 2);

  const page = await queryIndexedAssets(root, src, { q: "forgotten", offset: 0, limit: 24 });
  assert.equal(page.total, 1);
  assert.equal(page.assets[0].kind, "texture");
  assert.equal(page.assets[0].origin, "unregistered");
  assert.equal(page.assets[0].license, "unknown");
  assert.equal(page.assets[0].previewStatus, "clean");
});
