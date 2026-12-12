import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import {
  cpSync,
  existsSync,
  mkdirSync,
  mkdtempSync,
  readFileSync,
  readdirSync,
  renameSync,
  rmSync,
  symlinkSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import test from "node:test";
import { runInNewContext } from "node:vm";

import * as packageWeb from "../package_web.mjs";
import {
  packageWebArtifact,
  validateWebArtifact,
  verifyDependencySources,
  verifyWebPackage,
} from "../package_web.mjs";
import { minifyWebRelease } from "../minify_web_release.mjs";
import { createStoreZip, createZip, readStoreZip, readZip } from "../../core_harness/tool_lib/zip_store.mjs";
import { findStudioRoot } from "../lib/studio_root.mjs";
import { runtimeBuildWitness } from "../lib/runtime_build.mjs";
import { retainWasmSymbols } from "../lib/wasm_symbol_artifact.mjs";

const gameModuleRoot = resolve(fileURLToPath(new URL("../../../templates/template", import.meta.url)));
const studioRoot = findStudioRoot(gameModuleRoot);
const sha256 = (bytes) => createHash("sha256").update(bytes).digest("hex");
const readPackageZip = (bytes) => readZip(bytes, { allowDeflate: true }).entries;

function runtimeBuildRecord(target = "itch", preset = "wasm-release") {
  const inputs = [
    { id: "game", source: ".", files: 3, sha256: "1".repeat(64) },
    { id: "engine", source: "external/neotolis-engine", files: 5, sha256: "2".repeat(64) },
    { id: "feature:platform-sdk", source: "features/platform-sdk", files: 7, sha256: "3".repeat(64) },
  ];
  const adapter = target === "local" || target === "itch" ? "mock" : target;
  const profile = { target, adapter, preset, debugUi: false, devapi: false, analytics: false, eventsLogMirror: false };
  return {
    schema: "ai_studio.runtime_build.v2",
    fingerprint: sha256(Buffer.from(JSON.stringify({ inputs, profile }))),
    inputs,
    profile,
  };
}

function uleb(value) {
  const bytes = [];
  do {
    let next = value & 0x7f;
    value >>>= 7;
    if (value) next |= 0x80;
    bytes.push(next);
  } while (value);
  return Buffer.from(bytes);
}

function runtimeBoundWasm(record, base = RELEASE_WASM) {
  const name = Buffer.from("runtime_build", "ascii");
  const marker = Buffer.from(runtimeBuildWitness(record), "ascii");
  const payload = Buffer.concat([uleb(name.length), name, marker]);
  return Buffer.concat([base, Buffer.from([0]), uleb(payload.length), payload]);
}

const RELEASE_WASM = Buffer.from([
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
  0x01, 0x04, 0x01, 0x60, 0x00, 0x00,
  0x03, 0x02, 0x01, 0x00,
  0x05, 0x03, 0x01, 0x00, 0x01,
  0x07, 0x10, 0x02,
  0x06, 0x6d, 0x65, 0x6d, 0x6f, 0x72, 0x79, 0x02, 0x00,
  0x03, 0x72, 0x75, 0x6e, 0x00, 0x00,
  0x0a, 0x04, 0x01, 0x02, 0x00, 0x0b,
]);
const MEMORY_ONLY_WASM = Buffer.from([
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
  0x05, 0x03, 0x01, 0x00, 0x01,
  0x07, 0x0a, 0x01, 0x06, 0x6d, 0x65, 0x6d, 0x6f, 0x72, 0x79, 0x02, 0x00,
]);

function write(path, value) {
  mkdirSync(dirname(path), { recursive: true });
  writeFileSync(path, value);
}

function wasmCustomSection(name, payload = "") {
  const nameBytes = Buffer.from(name);
  const payloadBytes = Buffer.from(payload);
  const sectionSize = 1 + nameBytes.length + payloadBytes.length;
  assert.ok(nameBytes.length < 128 && sectionSize < 128);
  return Buffer.concat([
    Buffer.from([0, 97, 115, 109, 1, 0, 0, 0]),
    Buffer.from([0, sectionSize, nameBytes.length]),
    nameBytes,
    payloadBytes,
  ]);
}

function fixture(t, target = "itch", preset = "wasm-release") {
  const root = mkdtempSync(join(tmpdir(), "game-package-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const gameDir = join(root, "games", "test-game");
  const artifactDir = join(gameDir, "build", target === "local" ? preset : `${preset}-${target}`, "bin");
  const adapter = target === "local" || target === "itch" ? "mock" : target;
  const runtimeBuild = runtimeBuildRecord(target, preset);
  write(join(gameDir, "game.json"), `${JSON.stringify({
    schema: "ai_studio.game.v1", id: "test-game", title: "Test Game", storageNamespace: "test-game",
  }, null, 2)}\n`);
  write(join(gameDir, "dependencies.json"), `${JSON.stringify({
    schema: "ai_studio.game.dependencies.v3",
    engine: {
      source: "external/neotolis-engine", version: "11111111",
      revision: "1".repeat(40), compatibility: "tested",
    },
    features: [{
      id: "platform-sdk", source: "features/platform-sdk", version: "1.1.0",
      compatibility: "tested",
    }],
    compatibility: "tested game checkout",
  }, null, 2)}\n`);
  write(join(artifactDir, "index.html"), [
    "<!doctype html><script>",
    `window.__PLATFORM_SDK_CONFIG__ = Object.freeze({ target: '${target}', platformSdk: '${adapter}', release: true, runtimeBuildFingerprint: '${runtimeBuild.fingerprint}' });`,
    "</script><script type=\"module\">import './platform-sdk.js';</script><script src=\"game.js\"></script>",
  ].join("\n"));
  write(join(artifactDir, "game.js"), [
    "var wasmBinaryFile;",
    "function findWasmBinary() { return locateFile('game.wasm'); }",
    "async function instantiateAsync(binaryFile, imports) {",
    "  const response = fetch(binaryFile);",
    "  return WebAssembly.instantiateStreaming(response, imports);",
    "}",
    "async function createWasm() {",
    "  wasmBinaryFile ??= findWasmBinary();",
    "  return instantiateAsync(wasmBinaryFile, {});",
    "}",
    "createWasm();",
    "",
  ].join("\n"));
  write(join(artifactDir, "game.wasm"), runtimeBoundWasm(runtimeBuild));
  const emittedPath = join(artifactDir, "game.js.symbols");
  write(emittedPath, "0:main\n");
  retainWasmSymbols({ emittedPath, retainedPath: join(dirname(artifactDir), "game.js.symbols"),
    wasmPath: join(artifactDir, "game.wasm"), digestPath: join(dirname(artifactDir), "game.js.symbols.wasm.sha256") });
  write(join(artifactDir, "assets", "game.ntpack"), Buffer.from("pack"));
  write(join(artifactDir, "runtime-build.json"), `${JSON.stringify(runtimeBuild, null, 2)}\n`);
  for (const [from, to] of [
    ["platform-sdk.js", "platform-sdk.js"],
    [`adapters/${adapter}.js`, "platform-sdk-adapter.js"],
  ]) {
    cpSync(join(studioRoot, "features", "platform-sdk", "web", from), join(artifactDir, to));
  }
  return {
    root, gameDir, artifactDir, target, adapter, runtimeBuild,
    assetAuditProof: {
      schema: "ai_studio.game_release_asset_audit.v1",
      ok: true,
      runtimeFingerprint: runtimeBuild.fingerprint,
      assetPackSha256: sha256(Buffer.from("pack")),
    },
    dependencyVerifier: () => {},
    runtimeBuildVerifier: () => runtimeBuild,
  };
}

function declareFixturePacks(item, packs) {
  const declaration = { schema: "ai_studio.game.asset_packs.v1", packs };
  write(join(item.gameDir, "assets", "runtime-packs.json"), JSON.stringify(declaration));
  const record = item.runtimeBuild;
  const previous = record.fingerprint;
  record.assetPacks = declaration;
  record.fingerprint = sha256(Buffer.from(JSON.stringify({ inputs: record.inputs, profile: record.profile, assetPacks: declaration })));
  write(join(item.artifactDir, "runtime-build.json"), `${JSON.stringify(record, null, 2)}\n`);
  write(join(item.artifactDir, "game.wasm"), runtimeBoundWasm(record));
  const emittedPath = join(item.artifactDir, "game.js.symbols");
  write(emittedPath, "0:main\n");
  retainWasmSymbols({ emittedPath, retainedPath: join(dirname(item.artifactDir), "game.js.symbols"),
    wasmPath: join(item.artifactDir, "game.wasm"), digestPath: join(dirname(item.artifactDir), "game.js.symbols.wasm.sha256") });
  const htmlPath = join(item.artifactDir, "index.html");
  write(htmlPath, readFileSync(htmlPath, "utf8").replace(previous, record.fingerprint));
  item.assetAuditProof.runtimeFingerprint = record.fingerprint;
}

test("game-owned deferred packs are required in artifacts and reopen with the same declaration", (t) => {
  const item = fixture(t, "poki");
  const packs = ["assets/forest.ntpack", "assets/ruins.ntpack"];
  declareFixturePacks(item, packs);
  assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /missing/i);
  for (const path of packs) write(join(item.artifactDir, path), `content of ${path}`);
  const result = packageWebArtifact({ ...item, studioRoot });
  const entries = readPackageZip(readFileSync(result.zipPath));
  assert.deepEqual(JSON.parse(entries.get("release.json")).assetPacks.packs, packs);
  assert.ok(entries.has(packs[0]) && entries.has(packs[1]));
  assert.ok(!entries.has("assets/runtime-packs.json"));
  assert.deepEqual(verifyWebPackage({ ...result, studioRoot }), result.manifest);
  write(join(item.artifactDir, "assets", "undeclared.ntpack"), "extra");
  assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /unexpected|allowlist/i);
});

test("reopened ZIP rejects removed, extra, empty and invalidly declared deferred packs even with updated hashes", (t) => {
  for (const corruption of ["missing", "extra", "empty", "duplicate", "traversal", "undeclared", "coherent-remove", "coherent-remove-field"]) {
    const item = fixture(t);
    declareFixturePacks(item, ["assets/forest.ntpack"]);
    write(join(item.artifactDir, "assets", "forest.ntpack"), "forest");
    const result = packageWebArtifact({ ...item, studioRoot });
    const entries = readPackageZip(readFileSync(result.zipPath));
    const release = JSON.parse(entries.get("release.json"));
    if (corruption === "missing") entries.delete("assets/forest.ntpack");
    if (corruption === "extra") entries.set("assets/extra.ntpack", Buffer.from("extra"));
    if (corruption === "empty") entries.set("assets/forest.ntpack", Buffer.alloc(0));
    if (corruption === "duplicate") release.assetPacks.packs.push("assets/forest.ntpack");
    if (corruption === "traversal") release.assetPacks.packs.push("assets/../outside.ntpack");
    if (corruption === "undeclared") delete release.assetPacks;
    if (corruption.startsWith("coherent-remove")) {
      entries.delete("assets/forest.ntpack");
      if (corruption === "coherent-remove") release.assetPacks.packs = [];
      else delete release.assetPacks;
    }
    entries.set("release.json", Buffer.from(`${JSON.stringify(release, null, 2)}\n`));
    const zipBytes = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
    writeFileSync(result.zipPath, zipBytes);
    const manifest = result.manifest;
    manifest.artifact.size = zipBytes.length;
    manifest.artifact.sha256 = sha256(zipBytes);
    manifest.releaseMetadataSha256 = sha256(entries.get("release.json"));
    manifest.entries = [...entries].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
    writeFileSync(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);
    assert.throws(() => verifyWebPackage({ ...result, studioRoot }), /allowlist|payload is empty|asset pack/i, corruption);
  }
});

test("reopened ZIP rejects coherent removal of one pack while another declared pack remains", (t) => {
  const item = fixture(t);
  declareFixturePacks(item, ["assets/forest.ntpack", "assets/ruins.ntpack"]);
  for (const name of ["forest", "ruins"]) write(join(item.artifactDir, "assets", `${name}.ntpack`), name);
  const result = packageWebArtifact({ ...item, studioRoot });
  const entries = readPackageZip(readFileSync(result.zipPath));
  entries.delete("assets/forest.ntpack");
  const release = JSON.parse(entries.get("release.json"));
  release.assetPacks.packs = ["assets/ruins.ntpack"];
  entries.set("release.json", Buffer.from(`${JSON.stringify(release, null, 2)}\n`));
  const zipBytes = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
  writeFileSync(result.zipPath, zipBytes);
  const manifest = result.manifest;
  manifest.artifact.size = zipBytes.length;
  manifest.artifact.sha256 = sha256(zipBytes);
  manifest.releaseMetadataSha256 = sha256(entries.get("release.json"));
  manifest.entries = [...entries].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  writeFileSync(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);
  assert.throws(() => verifyWebPackage({ ...result, studioRoot }), /asset pack declaration does not match.*fingerprint/i);
});

test("artifact declaration must match the WASM-witnessed runtime declaration", (t) => {
  const item = fixture(t);
  declareFixturePacks(item, ["assets/forest.ntpack"]);
  write(join(item.artifactDir, "assets", "forest.ntpack"), "forest");
  write(join(item.artifactDir, "runtime-build.json"), JSON.stringify(runtimeBuildRecord(item.target)));
  assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /asset pack declaration does not match.*fingerprint/i);
});

test("package rejects a missing or stale asset audit before creating output", (t) => {
  const item = fixture(t);
  const outDir = join(item.root, "rejected");
  assert.throws(
    () => packageWebArtifact({ ...item, assetAuditProof: undefined, studioRoot, outDir }),
    /successful asset audit/,
  );
  assert.equal(existsSync(outDir), false);
  assert.throws(
    () => packageWebArtifact({
      ...item,
      assetAuditProof: { ...item.assetAuditProof, runtimeFingerprint: "0".repeat(64) },
      studioRoot,
      outDir,
    }),
    /successful asset audit/,
  );
  assert.equal(existsSync(outDir), false);
  assert.throws(
    () => packageWebArtifact({
      ...item,
      assetAuditProof: { ...item.assetAuditProof, assetPackSha256: "0".repeat(64) },
      studioRoot,
      outDir,
    }),
    /successful asset audit/,
  );
  assert.equal(existsSync(outDir), false);
});

test("final package is deterministic and binds the reopened ZIP to exact dependency revisions", (t) => {
  const item = fixture(t);
  const one = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "one") });
  const two = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "two") });

  assert.deepEqual(readFileSync(one.zipPath), readFileSync(two.zipPath));
  assert.equal(readFileSync(one.zipPath).readUInt16LE(8), 8);
  const manifestOne = JSON.parse(readFileSync(one.manifestPath, "utf8"));
  const manifestTwo = JSON.parse(readFileSync(two.manifestPath, "utf8"));
  assert.deepEqual(manifestOne, manifestTwo);
  assert.equal(manifestOne.schema, "ai_studio.game.artifact_manifest.v2");
  assert.equal(manifestOne.target, "itch");
  assert.equal(manifestOne.platformAdapter, "mock");
  assert.equal(manifestOne.dependencies.record.engine.revision, "1".repeat(40));
  assert.deepEqual(manifestOne.runtimeBuild, item.runtimeBuild);
  assert.match(manifestOne.artifact.sha256, /^[0-9a-f]{64}$/);
  assert.doesNotMatch(JSON.stringify(manifestOne), /game-package-|[A-Z]:\\|\/tmp\//i);
  assert.equal(Object.hasOwn(manifestOne, "timestamp"), false);
  assert.deepEqual(verifyWebPackage({ zipPath: one.zipPath, manifestPath: one.manifestPath, expectedTarget: "itch" }), manifestOne);

  const zip = readPackageZip(readFileSync(one.zipPath));
  assert.deepEqual([...zip.keys()], [...zip.keys()].toSorted());
  assert.ok(zip.has("release.json"));
  assert.deepEqual(JSON.parse(zip.get("runtime-build.json").toString("utf8")), item.runtimeBuild);
  assert.equal(JSON.parse(zip.get("release.json").toString("utf8")).dependenciesSha256.length, 64);
  assert.equal(JSON.parse(zip.get("release.json").toString("utf8")).runtimeBuildFingerprint, item.runtimeBuild.fingerprint);
});

test("shared package retains exact linked WASM symbols beside the ZIP", (t) => {
  const item = fixture(t);
  const buildDir = dirname(item.artifactDir);
  const result = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "release") });
  assert.equal(readFileSync(result.symbolsPath, "utf8"), "0:main\n");
  assert.equal(readPackageZip(readFileSync(result.zipPath)).has("game.js.symbols"), false);
  write(join(buildDir, "game.js.symbols.wasm.sha256"), "0".repeat(64));
  assert.throws(() => packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "stale") }), /digest/i);
});

test("Poki release embeds the selected platform backend into game.js", (t) => {
  const item = fixture(t, "poki");
  const result = packageWebArtifact({
    ...item,
    studioRoot,
    outDir: join(item.root, "release"),
    publisher: (temporary, destination) => {
      writeFileSync(destination, readFileSync(temporary));
      return true;
    },
  });
  const zip = readPackageZip(readFileSync(result.zipPath));

  assert.equal(zip.has("platform-sdk.js"), false);
  assert.equal(zip.has("platform-sdk-core.js"), false);
  assert.equal(zip.has("platform-sdk-adapter.js"), false);

  const gameJs = zip.get("game.js").toString("utf8");
  const sdkOffset = gameJs.indexOf("https://game-cdn.poki.com/scripts/v2/poki-sdk.js");
  const loaderOffset = gameJs.indexOf("WebAssembly.instantiateStreaming");
  assert.notEqual(sdkOffset, -1);
  assert.ok(loaderOffset > sdkOffset);
  assert.doesNotMatch(gameJs, /^\s*(?:import|export)\b/m);
});

test("assert-text release is named and bound to its recorded preset", (t) => {
  const item = fixture(t, "poki", "wasm-release-asserts");
  const result = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "release") });
  assert.match(result.zipPath, /test-game-poki-asserts-[0-9a-f]{16}\.zip$/);
  const entries = readPackageZip(readFileSync(result.zipPath));
  const release = JSON.parse(entries.get("release.json").toString("utf8"));
  assert.equal(release.build.preset, "wasm-release-asserts");
  assert.equal(verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: "poki" }).runtimeBuild.profile.preset,
    "wasm-release-asserts");
  release.build.preset = "wasm-release";
  entries.set("release.json", Buffer.from(`${JSON.stringify(release, null, 2)}\n`));
  const zipBytes = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
  writeFileSync(result.zipPath, zipBytes);
  const manifest = JSON.parse(readFileSync(result.manifestPath, "utf8"));
  manifest.artifact.size = zipBytes.length;
  manifest.artifact.sha256 = sha256(zipBytes);
  manifest.releaseMetadataSha256 = sha256(entries.get("release.json"));
  manifest.entries = [...entries].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  writeFileSync(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);
  assert.throws(() => verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: "poki" }), /preset/i);
});

test("release SDK evaluation failure reports and shows the fatal shell before rethrowing", () => {
  const calls = [];
  let fatalCount = 0;
  const source = packageWeb.wrapPlatformSdkBundleForRelease(Buffer.from("console.log('sdk initialization');"))
    .toString("utf8")
    .replace("try {\n", "try {\nthrow new Error('sdk evaluation fault');\n");
  const window = {
    __platformDiagnostics: { report: (kind, error) => calls.push([kind, error.message]) },
    __showRuntimeFatal: () => { fatalCount += 1; },
  };

  assert.throws(() => runInNewContext(source, { window, console }), /sdk evaluation fault/);
  assert.deepEqual(calls, [["boot.sdk_failed", "sdk evaluation fault"]]);
  assert.equal(fatalCount, 1);
});

test("release packaging accepts a minified platform SDK module bootstrap", (t) => {
  const item = fixture(t, "poki");
  const htmlPath = join(item.artifactDir, "index.html");
  writeFileSync(htmlPath, readFileSync(htmlPath, "utf8").replace(
    "import './platform-sdk.js';",
    'import"./platform-sdk.js";',
  ));

  const result = packageWebArtifact({
    ...item, studioRoot, outDir: join(item.root, "release"),
    publisher: (temporary, destination) => {
      writeFileSync(destination, readFileSync(temporary));
      return true;
    },
  });
  const html = readPackageZip(readFileSync(result.zipPath)).get("index.html").toString("utf8");
  assert.equal(html.includes("platform-sdk.js"), false);
});

test("release packaging accepts a same-line import immediately followed by the dynamic game.js loader", (t) => {
  const item = fixture(t, "poki");
  const htmlPath = join(item.artifactDir, "index.html");
  const dynamicLoader = "var gameScript=document.createElement(\"script\");gameScript.src=\"game.js\";document.body.appendChild(gameScript)";
  writeFileSync(htmlPath, readFileSync(htmlPath, "utf8").replace(
    "<script type=\"module\">import './platform-sdk.js';</script><script src=\"game.js\"></script>",
    `<script type=module>import"./platform-sdk.js";${dynamicLoader}</script>`,
  ));

  const result = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "release") });
  const html = readPackageZip(readFileSync(result.zipPath)).get("index.html").toString("utf8");
  assert.equal(html.includes("platform-sdk.js"), false);
});

test("bundled platform backend executes before the game loader for every adapter", () => {
  for (const adapter of ["mock", "poki", "yandex", "playgama", "crazygames", "wavedash"]) {
    const source = packageWeb.bundlePlatformIntoGame(
      Buffer.from("globalThis.__gameSawPlatformBackend = !!globalThis.__platformSdkInternalBackend;\n"),
      studioRoot,
      adapter,
    ).toString("utf8");
  const context = {
    clearInterval,
    clearTimeout,
    console,
    globalThis: null,
    Promise,
    setInterval,
    setTimeout,
  };
    context.globalThis = context;
    runInNewContext(source, context);
    assert.equal(context.__gameSawPlatformBackend, true, adapter);
  }
});

test("reopened Poki package rejects a substituted embedded adapter", (t) => {
  const item = fixture(t, "poki");
  const result = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "release") });
  const entries = readPackageZip(readFileSync(result.zipPath));
  entries.set("game.js", Buffer.from(entries.get("game.js").toString("utf8").replace(
    "https://game-cdn.poki.com/scripts/v2/poki-sdk.js",
    "https://cdn.example/substituted-sdk.js",
  )));
  const zipBytes = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
  writeFileSync(result.zipPath, zipBytes);
  const manifest = JSON.parse(readFileSync(result.manifestPath, "utf8"));
  manifest.artifact.size = zipBytes.length;
  manifest.artifact.sha256 = sha256(zipBytes);
  manifest.entries = [...entries].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  writeFileSync(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);

  assert.throws(
    () => verifyWebPackage({
      zipPath: result.zipPath,
      manifestPath: result.manifestPath,
      expectedTarget: "poki",
      studioRoot,
    }),
    /selected platform SDK source/i,
  );
});

test("upgraded verifier retains read compatibility with pre-fingerprint v1 packages", (t) => {
  const item = fixture(t);
  const current = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "current") });
  const entries = readPackageZip(readFileSync(current.zipPath));
  for (const path of ["game.js", "index.html", "platform-sdk.js", "platform-sdk-adapter.js"]) {
    entries.set(path, readFileSync(join(item.artifactDir, path)));
  }
  entries.delete("runtime-build.json");
  entries.set("index.html", Buffer.from(entries.get("index.html").toString("utf8")
    .replace(/, runtimeBuildFingerprint: '[0-9a-f]{64}'/, "")));
  const release = JSON.parse(entries.get("release.json").toString("utf8"));
  release.schema = "ai_studio.game.release.v1";
  delete release.runtimeBuildFingerprint;
  entries.set("release.json", Buffer.from(`${JSON.stringify(release, null, 2)}\n`));
  const zipBytes = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
  const zipPath = join(item.root, "legacy.zip");
  const manifestPath = join(item.root, "legacy.manifest.json");
  writeFileSync(zipPath, zipBytes);
  const manifest = JSON.parse(readFileSync(current.manifestPath, "utf8"));
  manifest.schema = "ai_studio.game.artifact_manifest.v1";
  delete manifest.runtimeBuild;
  manifest.artifact = { file: "legacy.zip", size: zipBytes.length, sha256: sha256(zipBytes) };
  manifest.releaseMetadataSha256 = sha256(entries.get("release.json"));
  manifest.entries = [...readStoreZip(zipBytes)].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  writeFileSync(manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);

  assert.deepEqual(verifyWebPackage({ zipPath, manifestPath, expectedTarget: "itch", studioRoot }), manifest);
});

test("artifact and reopened ZIP fail closed when runtime build bindings drift", (t) => {
  const htmlDrift = fixture(t);
  const htmlPath = join(htmlDrift.artifactDir, "index.html");
  write(htmlPath, readFileSync(htmlPath, "utf8").replace(htmlDrift.runtimeBuild.fingerprint, "0".repeat(64)));
  assert.throws(
    () => packageWebArtifact({ ...htmlDrift, studioRoot, outDir: join(htmlDrift.root, "html-drift") }),
    /runtime build fingerprint/i,
  );

  const recordDrift = fixture(t);
  write(join(recordDrift.artifactDir, "runtime-build.json"), `${JSON.stringify({
    ...recordDrift.runtimeBuild,
    fingerprint: "0".repeat(64),
  }, null, 2)}\n`);
  assert.throws(
    () => packageWebArtifact({ ...recordDrift, studioRoot, outDir: join(recordDrift.root, "record-drift") }),
    /runtime build fingerprint/i,
  );

  const staleWasm = fixture(t);
  write(join(staleWasm.artifactDir, "game.wasm"), RELEASE_WASM);
  assert.throws(
    () => packageWebArtifact({ ...staleWasm, studioRoot, outDir: join(staleWasm.root, "stale-wasm") }),
    /compiled runtime build fingerprint witness/i,
  );
});

test("reopened ZIP rejects CRC corruption and sidecar target mismatch", (t) => {
  const item = fixture(t);
  const result = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "release") });
  const corrupted = Buffer.from(readFileSync(result.zipPath));
  const central = corrupted.readUInt32LE(corrupted.length - 6);
  const wrongCrc = (corrupted.readUInt32LE(14) ^ 1) >>> 0;
  corrupted.writeUInt32LE(wrongCrc, 14);
  corrupted.writeUInt32LE(wrongCrc, central + 16);
  assert.throws(() => readPackageZip(corrupted), /CRC mismatch/i);
  writeFileSync(result.zipPath, corrupted);
  assert.throws(
    () => verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: "itch" }),
    /CRC|hash/i,
  );

  const clean = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "clean") });
  assert.throws(
    () => verifyWebPackage({ zipPath: clean.zipPath, manifestPath: clean.manifestPath, expectedTarget: "poki" }),
    /target mismatch/i,
  );
});

test("reopened verification re-derives the portal allowlist and dependency record instead of trusting the sidecar", (t) => {
  const item = fixture(t);
  const result = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "release") });
  const manifest = JSON.parse(readFileSync(result.manifestPath, "utf8"));
  const entries = readPackageZip(readFileSync(result.zipPath));
  entries.set("unexpected.txt", Buffer.from("hidden"));
  const repacked = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
  writeFileSync(result.zipPath, repacked);
  manifest.artifact.size = repacked.length;
  manifest.artifact.sha256 = sha256(repacked);
  manifest.entries = [...readStoreZip(repacked)].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  writeFileSync(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);
  assert.throws(
    () => verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: "itch", studioRoot }),
    /allowlist/i,
  );

  const clean = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "clean") });
  const badDependencies = JSON.parse(readFileSync(clean.manifestPath, "utf8"));
  badDependencies.dependencies.record.engine.revision = "3".repeat(40);
  badDependencies.dependencies.record.engine.version = "33333333";
  writeFileSync(clean.manifestPath, `${JSON.stringify(badDependencies, null, 2)}\n`);
  assert.throws(
    () => verifyWebPackage({ zipPath: clean.zipPath, manifestPath: clean.manifestPath, expectedTarget: "itch", studioRoot }),
    /dependency record hash mismatch/i,
  );
});

test("artifact validation fails closed on missing, case-drifted, unexpected, source, debug, and DevAPI payloads", (t) => {
  const cases = [
    ["missing asset", (item) => rmSync(join(item.artifactDir, "assets", "game.ntpack"), { force: true }), /missing required file.*assets\/game\.ntpack/i],
    ["case drift", (item) => {
      const from = join(item.artifactDir, "game.wasm");
      const bytes = readFileSync(from);
      rmSync(from);
      write(join(item.artifactDir, "Game.wasm"), bytes);
    }, /case mismatch.*game\.wasm/i],
    ["unexpected", (item) => write(join(item.artifactDir, "extra.txt"), "extra"), /unexpected file.*extra\.txt/i],
    ["source", (item) => write(join(item.artifactDir, "secret.c"), "source"), /source-only|unexpected file/i],
    ["debug", (item) => write(join(item.artifactDir, "platform-sdk-debug-ui.js"), "debug_test"), /debug|unexpected file/i],
    ["devapi", (item) => {
      const path = join(item.artifactDir, "game.js");
      write(path, `${readFileSync(path, "utf8")}\nwindow.__devapi = {};\n`);
    }, /development-only|DevAPI/i],
    ["audio browser smoke", (item) => {
      const path = join(item.artifactDir, "game.js");
      write(path, `${readFileSync(path, "utf8")}\n_game_audio_play_cue();\n`);
    }, /development-only|audio/i],
  ];
  for (const [name, mutate, expected] of cases) {
    const item = fixture(t);
    mutate(item);
    assert.throws(() => validateWebArtifact({ ...item, studioRoot }), expected, name);
  }
});

test("target and adapter must match both release metadata and selected platform source", (t) => {
  const item = fixture(t, "poki");
  write(join(item.artifactDir, "index.html"), readFileSync(join(item.artifactDir, "index.html"), "utf8").replace("target: 'poki'", "target: 'yandex'"));
  assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /target mismatch/i);

  const adapterMismatch = fixture(t, "poki");
  cpSync(
    join(studioRoot, "features", "platform-sdk", "web", "adapters", "mock.js"),
    join(adapterMismatch.artifactDir, "platform-sdk-adapter.js"),
  );
  assert.throws(() => validateWebArtifact({ ...adapterMismatch, studioRoot }), /adapter mismatch/i);
});

test("platform wrapper bytes must match the exact verified feature source", (t) => {
  for (const file of ["platform-sdk.js"]) {
    const item = fixture(t);
    write(join(item.artifactDir, file), "// substituted release wrapper\n");
    assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /platform.*mismatch/i, file);
  }
});

test("platform-sdk 3.0.0 artifacts require the shared diagnostics reporter", (t) => {
  const item = fixture(t);
  const dependencyPath = join(item.gameDir, "dependencies.json");
  const dependencies = JSON.parse(readFileSync(dependencyPath, "utf8"));
  dependencies.features[0].version = "3.0.0";
  write(dependencyPath, `${JSON.stringify(dependencies, null, 2)}\n`);

  assert.throws(
    () => validateWebArtifact({ ...item, studioRoot }),
    /platform diagnostics/i,
  );
  assert.throws(
    () => packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "release") }),
    /platform diagnostics/i,
  );
});

function diagnosticsFixture(t) {
  const item = fixture(t);
  const dependencyPath = join(item.gameDir, "dependencies.json");
  const dependencies = JSON.parse(readFileSync(dependencyPath, "utf8"));
  dependencies.features[0].version = "3.0.0";
  write(dependencyPath, `${JSON.stringify(dependencies, null, 2)}\n`);
  const reporter = [
    readFileSync(join(studioRoot, "features", "platform-sdk", "web", "release", "runtime-diagnostics.min.js"), "utf8").trimEnd(),
    "window.__platformDiagnostics = installPlatformDiagnostics(window, { storagePrefix: 'test-game.crash', runtimeScript: 'game.js' });",
  ].join("\n");
  const htmlPath = join(item.artifactDir, "index.html");
  const html = readFileSync(htmlPath, "utf8")
    .replace("</script><script type=\"module\">import './platform-sdk.js';</script>", [
      "</script>",
      `<script id=\"platform-diagnostics\">${reporter}</script>`,
      "<script type=\"module\">",
      "function startRuntime() { var gameScript = document.createElement('script'); gameScript.src = 'game.js'; document.body.appendChild(gameScript); }",
      "function failLocalBootstrap(error) { globalThis.__bootstrapFailure = error; }",
      "import('./platform-sdk.js').then(startRuntime, failLocalBootstrap);",
      "</script>",
    ].join("\n"))
    .replace("<script src=\"game.js\"></script>", "")
    .replace(/window\.__PLATFORM_SDK_CONFIG__ = Object\.freeze\(\{[^}]*\}\);/, (config) => `(function () { ${config} }()); window.__platformSdkSetLoadingProgress(0.01);`);
  write(htmlPath, html);
  return { ...item, reporter, htmlPath };
}

test("platform-sdk 3.0.0 validates the canonical diagnostics caught bootstrap after release minification", async (t) => {
  const item = diagnosticsFixture(t);
  assert.doesNotThrow(() => validateWebArtifact({ ...item, studioRoot }));

  const result = packageWebArtifact({
    ...item,
    studioRoot,
    outDir: join(item.root, "release"),
    publisher: (temporary, destination) => {
      writeFileSync(destination, readFileSync(temporary));
      return true;
    },
  });
  const entries = readPackageZip(readFileSync(result.zipPath));
  const minifiedArtifact = join(item.root, "minified-release");
  mkdirSync(minifiedArtifact);
  write(join(minifiedArtifact, "index.html"), entries.get("index.html"));
  await minifyWebRelease({ artifactDir: minifiedArtifact });
  entries.set("index.html", readFileSync(join(minifiedArtifact, "index.html")));
  const zip = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
  writeFileSync(result.zipPath, zip);
  const manifest = JSON.parse(readFileSync(result.manifestPath, "utf8"));
  manifest.artifact.size = zip.length;
  manifest.artifact.sha256 = sha256(zip);
  manifest.entries = [...entries].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  write(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);
  assert.doesNotThrow(() => verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: item.target, studioRoot }));
  const html = entries.get("index.html").toString("utf8");
  assert.equal(html.includes(item.reporter), true);
  assert.doesNotMatch(html, /\bimport\s*\(\s*["']\.\/platform-sdk\.js/);
});

test("caught bootstrap permits a capability-gated runtime loader but rejects dead branches", (t) => {
  const original = "function startRuntime() { var gameScript = document.createElement('script'); gameScript.src = 'game.js'; document.body.appendChild(gameScript); }";
  for (const [prefix, accepted] of [
    ["if (window.graphicsAvailable())", true],
    ["if (false)", false],
    ["if (0)", false],
    ["if (0) if (window.graphicsAvailable())", false],
    ["while (false) if (window.graphicsAvailable())", false],
    ["for (; false;) if (window.graphicsAvailable())", false],
  ]) {
    const item = diagnosticsFixture(t);
    const guarded = "function startRuntime() { " + prefix + " { var gameScript = document.createElement('script'); gameScript.src = 'game.js'; document.body.appendChild(gameScript); } }";
    const source = readFileSync(item.htmlPath, "utf8");
    assert.ok(source.includes(original));
    write(item.htmlPath, source.replace(original, guarded));
    if (accepted) assert.doesNotThrow(() => validateWebArtifact({ ...item, studioRoot }));
    else assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /entrypoint.*game\.js/i);
  }
});

test("caught bootstrap requires an executable standalone startRuntime call", (t) => {
  const bootstrap = "import('./platform-sdk.js').then(startRuntime, failLocalBootstrap);";
  for (const [label, replacement] of [
    ["declared", ""],
    ["arrow", "const never = () => startRuntime();"],
    ["arrow import", "const never = () => import('./platform-sdk.js').then(startRuntime, failLocalBootstrap);"],
    ["dead", "if (false) startRuntime();"],
    ["member", "holder.startRuntime();"],
    ["nested", "function later() { startRuntime(); }"],
    ["uncaught", "import('./platform-sdk.js').then(startRuntime);"],
  ]) {
    const item = diagnosticsFixture(t);
    write(item.htmlPath, readFileSync(item.htmlPath, "utf8").replace(bootstrap, replacement));
    assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /entrypoint.*game\.js/i, label);
  }
});

test("platform diagnostics accepts CMake CRLF substitution without accepting a changed body", (t) => {
  const item = diagnosticsFixture(t);
  write(item.htmlPath, readFileSync(item.htmlPath, "utf8").replace(item.reporter, item.reporter.replace(/\r?\n/g, "\r\n")));
  assert.doesNotThrow(() => validateWebArtifact({ ...item, studioRoot }));
  write(item.htmlPath, readFileSync(item.htmlPath, "utf8").replace("platform-diagnostics-ready", "platform-diagnostics-readz"));
  assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /diagnostics reporter.*shared source/i);
});

test("platform diagnostics accepts an explicit CMake crash prefix and runtime script", (t) => {
  const item = diagnosticsFixture(t);
  assert.throws(
    () => validateWebArtifact({ ...item, studioRoot, crashStoragePrefix: "plw crash" }),
    /safe storage key prefix/i,
  );
  assert.throws(
    () => validateWebArtifact({ ...item, studioRoot, runtimeScript: "plw client.js" }),
    /safe JavaScript filename/i,
  );
  const reporter = item.reporter
    .replace("test-game.crash", "plw.crash")
    .replace("runtimeScript: 'game.js'", "runtimeScript: 'plw_client.js'");
  write(item.htmlPath, readFileSync(item.htmlPath, "utf8").replace(item.reporter, reporter));

  assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /generated arguments/i);
  assert.doesNotThrow(() => validateWebArtifact({
    ...item, studioRoot, crashStoragePrefix: "plw.crash", runtimeScript: "plw_client.js",
  }));
  const result = packageWebArtifact({
    ...item, studioRoot, outDir: join(item.root, "release"),
    crashStoragePrefix: "plw.crash", runtimeScript: "plw_client.js",
  });
  assert.throws(
    () => verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: "itch", studioRoot }),
    /generated arguments/i,
  );
  assert.doesNotThrow(() => verifyWebPackage({
    zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: "itch", studioRoot,
    crashStoragePrefix: "plw.crash", runtimeScript: "plw_client.js",
  }));
});

test("platform-sdk 3.0.0 rejects missing, stale, duplicate, and late executable reporters", (t) => {
  const cases = [
    ["missing", (item) => write(item.htmlPath, readFileSync(item.htmlPath, "utf8").replace(`<script id=\"platform-diagnostics\">${item.reporter}</script>`, "")), /platform diagnostics/i],
    ["stale", (item) => write(item.htmlPath, readFileSync(item.htmlPath, "utf8").replace("platform-diagnostics-ready", "platform-diagnostics-readz")), /diagnostics reporter.*shared source/i],
    ["duplicate", (item) => write(item.htmlPath, readFileSync(item.htmlPath, "utf8").replace("<script type=\"module\">", `<script>${item.reporter}</script><script type=\"module\">`)), /platform diagnostics reporter/i],
    ["late", (item) => write(item.htmlPath, `${readFileSync(item.htmlPath, "utf8").replace(`<script id=\"platform-diagnostics\">${item.reporter}</script>\n`, "")}<script id=\"platform-diagnostics\">${item.reporter}</script>`), /platform diagnostics reporter must precede/i],
    ["module", (item) => write(item.htmlPath, readFileSync(item.htmlPath, "utf8").replace('<script id="platform-diagnostics">', '<script id="platform-diagnostics" type="module">')), /classic inline JavaScript/i],
    ["nomodule", (item) => write(item.htmlPath, readFileSync(item.htmlPath, "utf8").replace('<script id="platform-diagnostics">', '<script id="platform-diagnostics" nomodule>')), /classic inline JavaScript/i],
    ["external", (item) => write(item.htmlPath, readFileSync(item.htmlPath, "utf8").replace('<script id="platform-diagnostics">', '<script id="platform-diagnostics" src="diagnostics.js">')), /classic inline JavaScript/i],
  ];
  for (const [label, mutate, expected] of cases) {
    const item = diagnosticsFixture(t);
    mutate(item);
    assert.throws(() => validateWebArtifact({ ...item, studioRoot }), expected, label);
  }
});

test("reopened ZIP rejects a non-classic diagnostics reporter", (t) => {
  const item = diagnosticsFixture(t);
  const result = packageWebArtifact({
    ...item, studioRoot, outDir: join(item.root, "release"),
    publisher: (temporary, destination) => {
      writeFileSync(destination, readFileSync(temporary));
      return true;
    },
  });
  const entries = readPackageZip(readFileSync(result.zipPath));
  entries.set("index.html", Buffer.from(entries.get("index.html").toString("utf8").replace(
    '<script id="platform-diagnostics">', '<script id="platform-diagnostics" type="module">',
  )));
  const zipBytes = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
  writeFileSync(result.zipPath, zipBytes);
  const manifest = JSON.parse(readFileSync(result.manifestPath, "utf8"));
  manifest.artifact.size = zipBytes.length;
  manifest.artifact.sha256 = sha256(zipBytes);
  manifest.entries = [...entries].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  writeFileSync(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);

  assert.throws(
    () => verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: item.target, studioRoot }),
    /classic inline JavaScript/i,
  );
});

test("platform-sdk 3.0.0 release verification rechecks diagnostics and permits inert module filenames", (t) => {
  const item = diagnosticsFixture(t);
  write(item.htmlPath, readFileSync(item.htmlPath, "utf8").replace(
    "<script type=\"module\">",
    "<script>const archivedModuleName = 'platform-sdk.js';</script><script type=\"module\">",
  ));
  const result = packageWebArtifact({
    ...item,
    studioRoot,
    outDir: join(item.root, "release"),
    publisher: (temporary, destination) => {
      writeFileSync(destination, readFileSync(temporary));
      return true;
    },
  });
  const entries = readPackageZip(readFileSync(result.zipPath));
  entries.set("index.html", Buffer.from(entries.get("index.html").toString("utf8").replace("platform-diagnostics-ready", "platform-diagnostics-readz")));
  const zipBytes = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
  writeFileSync(result.zipPath, zipBytes);
  const manifest = JSON.parse(readFileSync(result.manifestPath, "utf8"));
  manifest.artifact.size = zipBytes.length;
  manifest.artifact.sha256 = sha256(zipBytes);
  manifest.entries = [...entries].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  writeFileSync(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);

  assert.throws(
    () => verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: item.target, studioRoot }),
    /diagnostics reporter.*shared source/i,
  );
});

test("release config requires one precise Object.freeze assignment and ignores no comment decoys", (t) => {
  const duplicate = fixture(t);
  const duplicatePath = join(duplicate.artifactDir, "index.html");
  const duplicateHtml = readFileSync(duplicatePath, "utf8");
  write(duplicatePath, `${duplicateHtml}\n<script>window.__PLATFORM_SDK_CONFIG__ = Object.freeze({ target: 'itch', platformSdk: 'mock', release: true, runtimeBuildFingerprint: '${duplicate.runtimeBuild.fingerprint}' });</script>`);
  assert.throws(() => validateWebArtifact({ ...duplicate, studioRoot }), /exactly one.*PLATFORM_SDK_CONFIG/i);

  const decoy = fixture(t);
  const decoyPath = join(decoy.artifactDir, "index.html");
  const wrongActual = readFileSync(decoyPath, "utf8").replace("target: 'itch'", "target: 'poki'");
  write(decoyPath, `<!-- window.__PLATFORM_SDK_CONFIG__ = Object.freeze({ target: 'itch', platformSdk: 'mock', release: true }); -->\n${wrongActual}`);
  assert.throws(() => validateWebArtifact({ ...decoy, studioRoot }), /exactly one.*PLATFORM_SDK_CONFIG|target mismatch/i);

  const commentOnly = fixture(t);
  const commentPath = join(commentOnly.artifactDir, "index.html");
  write(commentPath, "<!-- window.__PLATFORM_SDK_CONFIG__ = Object.freeze({ target: 'itch', platformSdk: 'mock', release: true }); --><script src='game.js'></script>");
  assert.throws(() => validateWebArtifact({ ...commentOnly, studioRoot }), /executable inline.*PLATFORM_SDK_CONFIG/i);

  for (const [label, html] of [
    ["JavaScript line comment", "<script>// window.__PLATFORM_SDK_CONFIG__ = Object.freeze({ target: 'itch', platformSdk: 'mock', release: true });\n</script><script src='game.js'></script>"],
    ["JavaScript string", "<script>const decoy = \"window.__PLATFORM_SDK_CONFIG__ = Object.freeze({ target: 'itch', platformSdk: 'mock', release: true });\";</script><script src='game.js'></script>"],
    ["external script body", "<script src='bootstrap.js'>window.__PLATFORM_SDK_CONFIG__ = Object.freeze({ target: 'itch', platformSdk: 'mock', release: true });</script><script src='game.js'></script>"],
    ["commented entrypoint", "<script>window.__PLATFORM_SDK_CONFIG__ = Object.freeze({ target: 'itch', platformSdk: 'mock', release: true });</script><script>// gameScript.src = 'game.js';</script>"],
  ]) {
    const item = fixture(t);
    write(join(item.artifactDir, "index.html"), html);
    assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /executable|config|entrypoint|game\.js/i, label);
  }
});

test("release config is recognized when terser's negate_iife rewrites the wrapping parens to a unary prefix", (t) => {
  const item = fixture(t);
  const path = join(item.artifactDir, "index.html");
  const html = readFileSync(path, "utf8").replace(
    /window\.__PLATFORM_SDK_CONFIG__ = Object\.freeze\(\{[^}]*\}\);/,
    (assignment) => `!function(){${assignment}}();`,
  );
  write(path, html);
  assert.doesNotThrow(() => validateWebArtifact({ ...item, studioRoot }));
});

test("release entrypoint is recognized when terser's negate_iife wraps the dynamic game.js loader", (t) => {
  const item = fixture(t);
  const path = join(item.artifactDir, "index.html");
  const config = `window.__PLATFORM_SDK_CONFIG__ = Object.freeze({ target: '${item.target}', platformSdk: '${item.adapter}', release: true, runtimeBuildFingerprint: '${item.runtimeBuild.fingerprint}' });`;
  const dynamicLoader = "var gameScript = document.createElement('script'); gameScript.src = 'game.js'; document.body.appendChild(gameScript);";
  const html = readFileSync(path, "utf8")
    .replace(/window\.__PLATFORM_SDK_CONFIG__ = Object\.freeze\(\{[^}]*\}\);/, `!function(){${config}${dynamicLoader}}();`)
    .replace("<script src=\"game.js\"></script>", "");
  write(path, html);
  assert.doesNotThrow(() => validateWebArtifact({ ...item, studioRoot }));
});

test("release entrypoint is recognized when a minifier drops the trailing semicolon (ASI) on the final loader statement", (t) => {
  const item = fixture(t);
  const path = join(item.artifactDir, "index.html");
  const dynamicLoader = "var gameScript=document.createElement(\"script\");gameScript.src=\"game.js\";document.body.appendChild(gameScript)";
  const html = readFileSync(path, "utf8")
    .replace("<script src=\"game.js\"></script>", `<script type=module>import"./platform-sdk.js";${dynamicLoader}</script>`)
    .replace(/<script type="module">import '\.\/platform-sdk\.js';<\/script>/, "");
  write(path, html);
  assert.doesNotThrow(() => validateWebArtifact({ ...item, studioRoot }));
});

test("release bootstrap ignores regex and non-executable script decoys and requires an attached dynamic entrypoint", (t) => {
  const config = `window.__PLATFORM_SDK_CONFIG__ = Object.freeze({ target: 'itch', platformSdk: 'mock', release: true, runtimeBuildFingerprint: '${runtimeBuildRecord().fingerprint}' });`;
  for (const [label, html] of [
    ["regex config", `<script>const decoy = /window.__PLATFORM_SDK_CONFIG__=Object.freeze({target:'itch',platformSdk:'mock',release:true});/;</script><script src="game.js"></script>`],
    ["regex entrypoint", `<script>${config}</script><script>const decoy = /gameScript.src='game.js'/;</script>`],
    ["non-executable external script", `<script>${config}</script><script type="application/json" src="game.js"></script>`],
    ["non-executable inline config", `<script type="application/json">${config}</script><script src="game.js"></script>`],
    ["dead release config", `<script>if (false) { ${config} }</script><script src="game.js"></script>`],
    ["unbraced dead release config", `<script>if (false) ${config}</script><script src="game.js"></script>`],
    ["unattached dynamic script", `<script>${config}</script><script>const gameScript = document.createElement('script'); gameScript.src = 'game.js';</script>`],
    ["dead dynamic script", `<script>${config}</script><script>if (false) { const gameScript = document.createElement('script'); gameScript.src = 'game.js'; document.body.appendChild(gameScript); }</script>`],
  ]) {
    const item = fixture(t);
    write(join(item.artifactDir, "index.html"), html);
    assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /executable|config|entrypoint|game\.js/i, label);
  }

  const attached = fixture(t);
  write(join(attached.artifactDir, "index.html"), [
    `<script>${config}</script>`,
    "<script>const gameScript = document.createElement('script'); gameScript.src = 'game.js'; document.body.appendChild(gameScript);</script>",
  ].join("\n"));
  assert.doesNotThrow(() => validateWebArtifact({ ...attached, studioRoot }));
});

test("release bundling rejects duplicate and unsupported platform SDK bootstraps", (t) => {
  for (const [label, mutate] of [
    ["duplicate import", (html) => html.replace(
      "import './platform-sdk.js';",
      "import './platform-sdk.js';\n  import './platform-sdk.js';",
    )],
    ["external module", (html) => html.replace(
      "<script type=\"module\">",
      "<script type=\"module\" src=\"platform-sdk.js\">",
    )],
    ["dynamic import", (html) => html.replace(
      "import './platform-sdk.js';",
      "import('./platform-sdk.js');",
    )],
  ]) {
    const item = fixture(t);
    const htmlPath = join(item.artifactDir, "index.html");
    write(htmlPath, mutate(readFileSync(htmlPath, "utf8")));
    assert.throws(
      () => packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, label.replaceAll(" ", "-")) }),
      /platform SDK.*bootstrap|platform-sdk\.js/i,
      label,
    );
  }
});

test("Emscripten 7 can inline the linked loader in an invoked async function", (t) => {
  const game = fixture(t);
  const path = join(game.artifactDir, "game.js");
  const helpers = readFileSync(path, "utf8").split("async function createWasm")[0];
  const init = "wasmBinaryFile ??= findWasmBinary();";
  const load = "var result = await instantiateAsync(wasmBinaryFile, {});";
  const inline = `(async function(){${init}${load}})().then(()=>run());`;
  write(path, helpers + inline);
  assert.doesNotThrow(() => validateWebArtifact({ ...game, studioRoot }));
  for (const invalid of [
    inline.replace("})()", "})"),
    "false && " + inline,
    inline.replace("wasmBinaryFile, {}", "'other.wasm', {}"),
    inline.replace("wasmBinaryFile, {}", "'wasmBinaryFile', {}"),
    inline.replace(load, "return;" + load),
    inline.replace(load, "false && instantiateAsync(wasmBinaryFile, {});"),
    inline.replace(load, "wasmBinaryFile = 'other.wasm';" + load),
    inline.replace(init + load, load + init),
    inline.replace(init + load, init + "})();(async function(){" + load),
  ]) {
    write(path, helpers + invalid);
    assert.throws(() => validateWebArtifact({ ...game, studioRoot }), /linked executable/);
  }
});

test("game.js must be an executable Emscripten-like loader before packaging and after ZIP reopen", (t) => {
  const placeholder = fixture(t);
  write(join(placeholder.artifactDir, "game.js"), "console.log('placeholder');\n");
  assert.throws(
    () => validateWebArtifact({ ...placeholder, studioRoot }),
    /game\.wasm|WebAssembly|Emscripten|loader/i,
  );

  const reopened = fixture(t);
  const result = packageWebArtifact({ ...reopened, studioRoot, outDir: join(reopened.root, "reopened-loader") });
  const entries = readPackageZip(readFileSync(result.zipPath));
  entries.set("game.js", Buffer.from("console.log('placeholder');\n"));
  const zipBytes = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
  writeFileSync(result.zipPath, zipBytes);
  const manifest = JSON.parse(readFileSync(result.manifestPath, "utf8"));
  manifest.artifact.size = zipBytes.length;
  manifest.artifact.sha256 = sha256(zipBytes);
  manifest.entries = [...readStoreZip(zipBytes)].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  writeFileSync(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);
  assert.throws(
    () => verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: "itch", studioRoot }),
    /game\.wasm|WebAssembly|Emscripten|loader/i,
  );

  const deadLoader = [
    "const wasmBinaryFile = 'game.wasm';",
    "function createWasm() {}",
    "if (false) WebAssembly.instantiate(new Uint8Array(), {});",
    "",
  ].join("\n");
  const deadBeforePackage = fixture(t);
  write(join(deadBeforePackage.artifactDir, "game.js"), deadLoader);
  assert.throws(
    () => validateWebArtifact({ ...deadBeforePackage, studioRoot }),
    /game\.wasm|WebAssembly|Emscripten|loader/i,
  );

  const deadReopened = fixture(t);
  const deadResult = packageWebArtifact({ ...deadReopened, studioRoot, outDir: join(deadReopened.root, "dead-reopened-loader") });
  const deadEntries = readPackageZip(readFileSync(deadResult.zipPath));
  deadEntries.set("game.js", Buffer.from(deadLoader));
  const deadZipBytes = createStoreZip([...deadEntries].map(([path, bytes]) => ({ path, bytes })));
  writeFileSync(deadResult.zipPath, deadZipBytes);
  const deadManifest = JSON.parse(readFileSync(deadResult.manifestPath, "utf8"));
  deadManifest.artifact.size = deadZipBytes.length;
  deadManifest.artifact.sha256 = sha256(deadZipBytes);
  deadManifest.entries = [...readStoreZip(deadZipBytes)].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  writeFileSync(deadResult.manifestPath, `${JSON.stringify(deadManifest, null, 2)}\n`);
  assert.throws(
    () => verifyWebPackage({ zipPath: deadResult.zipPath, manifestPath: deadResult.manifestPath, expectedTarget: "itch", studioRoot }),
    /game\.wasm|WebAssembly|Emscripten|loader/i,
  );

  for (const [label, instantiation] of [
    ["short-circuited instantiate", "false && WebAssembly.instantiateStreaming(response, imports);"],
    ["unbraced dead returned instantiate", "if (false) return WebAssembly.instantiateStreaming(response, imports);"],
  ]) {
    const item = fixture(t);
    write(join(item.artifactDir, "game.js"), [
      "var wasmBinaryFile;",
      "function findWasmBinary() { return locateFile('game.wasm'); }",
      "async function instantiateAsync(binaryFile, imports) {",
      "  const response = fetch(binaryFile);",
      `  ${instantiation}`,
      "}",
      "async function createWasm() {",
      "  wasmBinaryFile ??= findWasmBinary();",
      "  return instantiateAsync(wasmBinaryFile, {});",
      "}",
      "createWasm();",
      "",
    ].join("\n"));
    assert.throws(
      () => validateWebArtifact({ ...item, studioRoot }),
      /game\.wasm|WebAssembly|Emscripten|loader/i,
      label,
    );
  }

  for (const [label, finderBody, initializer] of [
    ["dead game.wasm finder", "if (false) return locateFile('game.wasm'); return locateFile('other.wasm');", "wasmBinaryFile ??= findWasmBinary();"],
    ["dead path initializer", "return locateFile('game.wasm');", "if (false) wasmBinaryFile ??= findWasmBinary();"],
  ]) {
    const item = fixture(t);
    write(join(item.artifactDir, "game.js"), [
      "var wasmBinaryFile;",
      `function findWasmBinary() { ${finderBody} }`,
      "async function instantiateAsync(binaryFile, imports) {",
      "  const response = fetch(binaryFile);",
      "  return WebAssembly.instantiateStreaming(response, imports);",
      "}",
      "async function createWasm() {",
      `  ${initializer}`,
      "  return instantiateAsync(wasmBinaryFile, {});",
      "}",
      "createWasm();",
      "",
    ].join("\n"));
    assert.throws(
      () => validateWebArtifact({ ...item, studioRoot }),
      /game\.wasm|WebAssembly|Emscripten|loader/i,
      label,
    );
  }
});

test("release WASM rejects invalid structure, debug custom sections, and DevAPI symbols", (t) => {
  for (const [label, bytes, expected] of [
    ["empty module", Buffer.from([0, 97, 115, 109, 1, 0, 0, 0]), /empty|module shape|sections/i],
    ["memory-only module", MEMORY_ONLY_WASM, /game module shape|function export/i],
    ["invalid magic", Buffer.from("not-wasm"), /WebAssembly magic|WASM/i],
    ["invalid section structure", Buffer.from([0, 97, 115, 109, 1, 0, 0, 0, 1, 1, 0xff]), /invalid WebAssembly structure|WASM/i],
    ["debug name", wasmCustomSection("name", "symbols"), /debug|custom section|name/i],
    ["DevAPI symbol", wasmCustomSection("metadata", "nt_devapi_command"), /DevAPI|debug marker/i],
    ["audio browser-smoke symbol", wasmCustomSection("metadata", "game_audio_play_cue"), /audio|forbidden/i],
  ]) {
    const item = fixture(t);
    write(join(item.artifactDir, "game.wasm"), bytes);
    assert.throws(() => validateWebArtifact({ ...item, studioRoot }), expected, label);
  }
});

test("web packaging requires exactly one canonical platform-sdk dependency", (t) => {
  for (const mutate of [
    (value) => { value.features = []; },
    (value) => { value.features.push({ ...value.features[0], id: "platform-sdk-copy" }); },
  ]) {
    const item = fixture(t);
    const path = join(item.gameDir, "dependencies.json");
    const value = JSON.parse(readFileSync(path, "utf8"));
    mutate(value);
    write(path, JSON.stringify(value));
    assert.throws(() => packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "out") }), /exactly one canonical platform-sdk dependency/i);
  }

  const direct = fixture(t);
  const directDependencies = JSON.parse(readFileSync(join(direct.gameDir, "dependencies.json"), "utf8"));
  directDependencies.features = [];
  assert.throws(
    () => verifyDependencySources({ studioRoot, dependencies: directDependencies }),
    /exactly one canonical platform-sdk dependency/i,
  );

  const reopened = fixture(t);
  const result = packageWebArtifact({ ...reopened, studioRoot, outDir: join(reopened.root, "reopened") });
  const manifest = JSON.parse(readFileSync(result.manifestPath, "utf8"));
  manifest.dependencies.record.features = [];
  const dependencyBytes = Buffer.from(`${JSON.stringify(manifest.dependencies.record, null, 2)}\n`, "utf8");
  manifest.dependencies.sha256 = sha256(dependencyBytes);
  const entries = readPackageZip(readFileSync(result.zipPath));
  const release = JSON.parse(entries.get("release.json").toString("utf8"));
  release.dependenciesSha256 = manifest.dependencies.sha256;
  entries.set("release.json", Buffer.from(`${JSON.stringify(release, null, 2)}\n`, "utf8"));
  const zipBytes = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
  writeFileSync(result.zipPath, zipBytes);
  manifest.artifact.size = zipBytes.length;
  manifest.artifact.sha256 = sha256(zipBytes);
  manifest.releaseMetadataSha256 = sha256(entries.get("release.json"));
  manifest.entries = [...readStoreZip(zipBytes)].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  writeFileSync(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);
  assert.throws(
    () => verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: "itch", studioRoot }),
    /exactly one canonical platform-sdk dependency/i,
  );
});

test("placeholder Playgama configuration and dependency placeholders are rejected before ZIP creation", (t) => {
  const playgama = fixture(t, "playgama");
  cpSync(
    join(studioRoot, "features", "platform-sdk", "web", "portal", "playgama-bridge-config.json"),
    join(playgama.artifactDir, "playgama-bridge-config.json"),
  );
  assert.throws(() => packageWebArtifact({ ...playgama, studioRoot, outDir: join(playgama.root, "out") }), /placeholder/i);

  const deps = fixture(t);
  const dependencyPath = join(deps.gameDir, "dependencies.json");
  const value = JSON.parse(readFileSync(dependencyPath, "utf8"));
  value.engine.revision = "HEAD";
  write(dependencyPath, JSON.stringify(value));
  assert.throws(() => packageWebArtifact({ ...deps, studioRoot, outDir: join(deps.root, "out") }), /revision/i);
});

test("artifact inventory rejects symlinks before reading payloads", (t) => {
  const item = fixture(t);
  const outside = join(item.root, "outside");
  write(join(outside, "payload.txt"), "outside");
  const link = join(item.artifactDir, "linked");
  symlinkSync(outside, link, process.platform === "win32" ? "junction" : "dir");
  assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /symlink is forbidden/i);
});

test("release output rejects a redirected directory", (t) => {
  const item = fixture(t, "poki");
  const external = join(item.root, "external-output");
  mkdirSync(external);
  const redirect = join(item.root, "redirected-output");
  symlinkSync(external, redirect, process.platform === "win32" ? "junction" : "dir");
  assert.throws(() => packageWebArtifact({ ...item, studioRoot, outDir: redirect }), /output directory redirects/i);
  assert.deepEqual(readdirSync(external), []);
});

test("STORE ZIP parser rejects unsafe names, case collisions, descriptors, hidden gaps, and trailing bytes", () => {
  for (const path of ["/absolute", "C:/drive", "../escape", "a/../escape", "a\\b", "a\0b"]) {
    assert.throws(() => createStoreZip([{ path, bytes: Buffer.from("x") }]), /invalid ZIP entry path/i, path);
  }
  assert.throws(() => createStoreZip([
    { path: "A.txt", bytes: Buffer.from("a") },
    { path: "a.txt", bytes: Buffer.from("b") },
  ]), /case-colliding/i);

  const clean = createStoreZip([{ path: "a.txt", bytes: Buffer.from("a") }]);
  const descriptor = Buffer.from(clean);
  descriptor.writeUInt16LE(0x0808, 6);
  assert.throws(() => readStoreZip(descriptor), /deterministic UTF-8 STORE|metadata mismatch/i);
  const hidden = Buffer.concat([Buffer.from([0]), clean]);
  assert.throws(() => readStoreZip(hidden), /bounds|missing|hidden|signature/i);
  assert.throws(() => readStoreZip(Buffer.concat([clean, Buffer.from([0])])), /end record/i);
});

test("DEFLATE ZIP checks extraction size and consumes each compressed stream exactly", () => {
  const raw = Buffer.from("repeat ".repeat(300));
  const clean = createZip([{ path: "a.txt", bytes: raw }], { compression: "deflate" });
  assert.deepEqual(readPackageZip(clean).get("a.txt"), raw);
  assert.throws(() => readStoreZip(clean), /deterministic UTF-8 STORE/i);
  const central = clean.readUInt32LE(clean.length - 6);
  for (const [declaredSize, expected] of [[200 * 1024 ** 2 + 1, /extracted size limit/i], [1, /invalid ZIP DEFLATE data/i]]) {
    const lying = Buffer.from(clean);
    lying.writeUInt32LE(declaredSize, 22);
    lying.writeUInt32LE(declaredSize, central + 24);
    assert.throws(() => readPackageZip(lying), expected);
  }
  const trailing = Buffer.concat([clean.subarray(0, central), Buffer.from([0]), clean.subarray(central)]);
  const compressed = clean.readUInt32LE(18);
  trailing.writeUInt32LE(compressed + 1, 18);
  trailing.writeUInt32LE(compressed + 1, central + 1 + 20);
  trailing.writeUInt32LE(central + 1, trailing.length - 6);
  assert.throws(() => readPackageZip(trailing), /stream bounds mismatch/i);
});

test("reopening web packages accepts historical STORE itch archives and keeps other targets STORE", (t) => {
  for (const target of ["itch", "poki"]) {
    const item = fixture(t, target);
    const result = packageWebArtifact({ ...item, studioRoot });
    const zipBytes = readFileSync(result.zipPath);
    assert.equal(zipBytes.readUInt16LE(8), target === "itch" ? 8 : 0);
    const files = [...readPackageZip(zipBytes)].map(([path, bytes]) => ({ path, bytes }));
    const archive = createZip(files, { compression: target === "itch" ? "store" : "deflate" });
    writeFileSync(result.zipPath, archive);
    const manifest = JSON.parse(readFileSync(result.manifestPath, "utf8"));
    manifest.artifact.size = archive.length;
    manifest.artifact.sha256 = sha256(archive);
    writeFileSync(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);
    if (target === "itch") assert.deepEqual(verifyWebPackage({ ...result, studioRoot, expectedTarget: target }), manifest);
    else assert.throws(() => verifyWebPackage({ ...result, studioRoot, expectedTarget: target }), /deterministic UTF-8 STORE/i);
  }
});

test("release packaging preserves escaped notices for adapted CC BY 3.0 assets", (t) => {
  const item = fixture(t);
  write(join(item.gameDir, "assets/release_inputs.json"), JSON.stringify({ schema: "ai_studio.game_release_assets.v2" }));
  write(join(item.gameDir, "assets/release-provenance.json"), JSON.stringify({
    schema: "ai_studio.game_release_provenance.v1",
    records: [{
      asset: "assets/models/cabinet.glb",
      license: "CC-BY-3.0",
      credit_text: "File Cabinet by A & B at https://example.org/model",
      license_url: "https://creativecommons.org/licenses/by/3.0/",
      transform: "Recolored <red> and </pre></template> changed the pivot.",
    }],
  }));
  const staged = readFileSync(join(item.artifactDir, "index.html"));
  const result = packageWebArtifact({ ...item, studioRoot });
  const entry = readPackageZip(readFileSync(result.zipPath)).get("index.html").toString("utf8");
  assert.match(entry, /<template id="asset-notices"><pre>[\s\S]*File Cabinet by A &amp; B at https:\/\/example\.org\/model/);
  assert.match(entry, /https:\/\/creativecommons\.org\/licenses\/by\/3\.0\//);
  assert.match(entry, /Recolored &lt;red&gt; and &lt;\/pre&gt;&lt;\/template&gt; changed the pivot\./);
  assert.deepEqual(readFileSync(join(item.artifactDir, "index.html")), staged);
  assert.deepEqual(verifyWebPackage({ ...result, studioRoot }), result.manifest);
});

test("package verification requires byte-canonical ZIP headers after reopen", (t) => {
  const item = fixture(t);
  const result = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "release") });
  const bytes = Buffer.from(readFileSync(result.zipPath));
  const central = bytes.indexOf(Buffer.from([0x50, 0x4b, 0x01, 0x02]));
  assert.notEqual(central, -1);
  bytes.writeUInt16LE(21, central + 4);
  writeFileSync(result.zipPath, bytes);
  const manifest = JSON.parse(readFileSync(result.manifestPath, "utf8"));
  manifest.artifact.size = bytes.length;
  manifest.artifact.sha256 = sha256(bytes);
  writeFileSync(result.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);
  assert.throws(
    () => verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: "itch", studioRoot }),
    /canonical ZIP/i,
  );
});

test("a conflicting sidecar is detected before publish and cannot orphan the ZIP", (t) => {
  const item = fixture(t);
  const seed = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "seed") });
  const outDir = join(item.root, "conflict");
  mkdirSync(outDir, { recursive: true });
  write(join(outDir, seed.manifestPath.split(/[\\/]/).at(-1)), "conflict\n");

  assert.throws(() => packageWebArtifact({ ...item, studioRoot, outDir }), /different deterministic artifact/i);
  assert.equal(existsSync(join(outDir, seed.zipPath.split(/[\\/]/).at(-1))), false);

  const failedOut = join(item.root, "second-publish-failure");
  let publishes = 0;
  assert.throws(() => packageWebArtifact({
    ...item,
    studioRoot,
    outDir: failedOut,
    publisher: (temp, final) => {
      publishes += 1;
      if (publishes === 2) throw new Error("injected ZIP publish failure");
      writeFileSync(final, readFileSync(temp));
      rmSync(temp, { force: true });
      return true;
    },
  }), /injected ZIP publish failure/);
  assert.equal(readdirSync(failedOut).some((name) => name.endsWith(".zip")), false);
  assert.equal(readdirSync(failedOut).some((name) => name.endsWith(".manifest.json")), false);
  const retried = packageWebArtifact({ ...item, studioRoot, outDir: failedOut });
  assert.equal(existsSync(retried.zipPath), true);
  assert.equal(existsSync(retried.manifestPath), true);
  assert.doesNotThrow(() => verifyWebPackage({
    zipPath: retried.zipPath,
    manifestPath: retried.manifestPath,
    expectedTarget: "itch",
    studioRoot,
  }));

  const interleavedOut = join(item.root, "interleaved");
  assert.throws(() => packageWebArtifact({
    ...item,
    studioRoot,
    outDir: interleavedOut,
    publisher: (temp, final) => {
      renameSync(temp, final);
      packageWebArtifact({ ...item, studioRoot, outDir: interleavedOut });
    },
  }), /already being published/);
  const nested = packageWebArtifact({ ...item, studioRoot, outDir: interleavedOut });
  assert.equal(existsSync(nested.zipPath), true);
  assert.equal(existsSync(nested.manifestPath), true);
  assert.doesNotThrow(() => verifyWebPackage({
    zipPath: nested.zipPath,
    manifestPath: nested.manifestPath,
    expectedTarget: "itch",
    studioRoot,
  }));
});

test("packaging runs default dependency-source verification for exact source revisions", (t) => {
  const item = fixture(t);
  delete item.dependencyVerifier;
  const path = join(item.gameDir, "dependencies.json");
  const value = JSON.parse(readFileSync(path, "utf8"));
  value.engine.revision = "3".repeat(40);
  write(path, JSON.stringify(value));
  assert.throws(() => packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "out") }), /revision|version|dependency source/i);
});

test("dependency proof confines exact owners and checks metadata revisions and relevant cleanliness", (t) => {
  const root = mkdtempSync(join(tmpdir(), "dependency-proof-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  write(join(root, "external", "neotolis-engine", "engine", "version", "nt_version.h"), "const char *nt_version_engine(void);\n");
  write(join(root, "features", "platform-sdk", "feature.json"), JSON.stringify({ id: "platform-sdk", version: "1.1.0" }));
  const engineRevision = "1".repeat(40);
  const studioRevision = "2".repeat(40);
  const dependencies = {
    schema: "ai_studio.game.dependencies.v3",
    engine: { source: "external/neotolis-engine", version: engineRevision.slice(0, 8), revision: engineRevision, compatibility: "tested" },
    features: [{ id: "platform-sdk", source: "features/platform-sdk", version: "1.1.0", compatibility: "tested" }],
    compatibility: "tested",
  };
  let dirty = "";
  const git = (cwd, args) => {
    const key = args.join(" ");
    if (key === "rev-parse HEAD") return { status: 0, stdout: cwd.includes("neotolis-engine") ? engineRevision : studioRevision };
    if (key.startsWith("ls-tree HEAD")) return { status: 0, stdout: `160000 commit ${engineRevision}\texternal/neotolis-engine` };
    if (key.startsWith("status ")) return { status: 0, stdout: key.endsWith("features/platform-sdk") ? dirty : "" };
    return { status: 1, stderr: `unexpected git call: ${key}` };
  };

  assert.deepEqual(verifyDependencySources({ studioRoot: root, dependencies, git }), { studioRevision, engineRevision });
  const wrongVersion = structuredClone(dependencies);
  wrongVersion.features[0].version = "1.2.0";
  assert.throws(() => verifyDependencySources({ studioRoot: root, dependencies: wrongVersion, git }), /version mismatch/i);
  const semverEngine = structuredClone(dependencies);
  semverEngine.engine.version = "0.1.0";
  assert.throws(() => verifyDependencySources({ studioRoot: root, dependencies: semverEngine, git }), /engine dependency version record is invalid/i);
  const foreignPrefix = structuredClone(dependencies);
  foreignPrefix.engine.version = "22222222";
  assert.throws(() => verifyDependencySources({ studioRoot: root, dependencies: foreignPrefix, git }), /engine dependency version prefix 22222222 does not match revision/i);
  dirty = " M features/platform-sdk/feature.json";
  assert.throws(() => verifyDependencySources({ studioRoot: root, dependencies, git }), /source is dirty/i);
  const escaped = structuredClone(dependencies);
  escaped.engine.source = "../neotolis-engine";
  assert.throws(() => verifyDependencySources({ studioRoot: root, dependencies: escaped, git }), /source must be exactly/i);
});

test("release artifact rejects a matching witness with debug compiler flags", (t) => {
  const item = fixture(t);
  const profile = { ...item.runtimeBuild.profile, debugUi: true };
  const runtimeBuild = {
    ...item.runtimeBuild,
    profile,
    fingerprint: sha256(Buffer.from(JSON.stringify({ inputs: item.runtimeBuild.inputs, profile }))),
  };
  write(join(item.artifactDir, "runtime-build.json"), JSON.stringify(runtimeBuild, null, 2) + "\n");
  write(join(item.artifactDir, "index.html"), readFileSync(join(item.artifactDir, "index.html"), "utf8")
    .replace(item.runtimeBuild.fingerprint, runtimeBuild.fingerprint));
  write(join(item.artifactDir, "game.wasm"), runtimeBoundWasm(runtimeBuild));
  assert.throws(() => validateWebArtifact({ ...item, runtimeBuild, studioRoot }), /runtime build profile/i);
});

test("release artifact rejects an explicit non-proof preview record", (t) => {
  const item = fixture(t);
  write(join(item.artifactDir, "runtime-build.json"), JSON.stringify({
    schema: "ai_studio.runtime_build.preview.v1", proof: "none", preset: "wasm-debug", target: "local",
  }, null, 2) + "\n");
  assert.throws(() => validateWebArtifact({ ...item, studioRoot }), /preview web artifacts cannot be packaged/i);
});

test("reopened ZIP rejects a matching witness with debug compiler flags", (t) => {
  const item = fixture(t);
  const result = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "release") });
  const entries = readPackageZip(readFileSync(result.zipPath));
  const profile = { ...item.runtimeBuild.profile, debugUi: true };
  const runtimeBuild = {
    ...item.runtimeBuild, profile,
    fingerprint: sha256(Buffer.from(JSON.stringify({ inputs: item.runtimeBuild.inputs, profile }))),
  };
  entries.set("runtime-build.json", Buffer.from(JSON.stringify(runtimeBuild, null, 2) + "\n"));
  entries.set("game.wasm", runtimeBoundWasm(runtimeBuild));
  const release = JSON.parse(entries.get("release.json").toString("utf8"));
  release.runtimeBuildFingerprint = runtimeBuild.fingerprint;
  entries.set("release.json", Buffer.from(JSON.stringify(release, null, 2) + "\n"));
  entries.set("index.html", Buffer.from(entries.get("index.html").toString("utf8")
    .replace(item.runtimeBuild.fingerprint, runtimeBuild.fingerprint)));
  const zip = createStoreZip([...entries].map(([path, bytes]) => ({ path, bytes })));
  writeFileSync(result.zipPath, zip);
  const manifest = JSON.parse(readFileSync(result.manifestPath, "utf8"));
  manifest.runtimeBuild = runtimeBuild;
  manifest.releaseMetadataSha256 = sha256(entries.get("release.json"));
  manifest.artifact = { ...manifest.artifact, size: zip.length, sha256: sha256(zip) };
  manifest.entries = [...readStoreZip(zip)].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  writeFileSync(result.manifestPath, JSON.stringify(manifest, null, 2) + "\n");
  assert.throws(() => verifyWebPackage({ zipPath: result.zipPath, manifestPath: result.manifestPath, expectedTarget: "itch", studioRoot }), /reopened ZIP runtime build profile mismatch/i);
});

/* A portal-specific member is where a release could quietly point saves or the
   publisher's project somewhere else, so each one stays a literal the build
   cannot compute, and the sequence is fixed. */
test("release config takes portal members as literals, in order, or not at all", (t) => {
  const member = (extra) => (t2) => {
    const item = fixture(t2);
    const path = join(item.artifactDir, "index.html");
    write(path, readFileSync(path, "utf8").replace(" });\n</script>", `${extra} });\n</script>`));
    return item;
  };

  const accepted = member(", saveEndpoint: 'https://saves.example/cloud'"
    + ", gamePushProjectId: '30356'"
    + ", gamePushPublicToken: 'vVMwyT51ffktwvnINjYFkstEEhbKQgc7'")(t);
  assert.doesNotThrow(() => validateWebArtifact({ ...accepted, studioRoot }));

  for (const [label, extra] of [
    ["computed project id", ", gamePushProjectId: String(30356)"],
    ["project id that is not a number", ", gamePushProjectId: 'thirty'"],
    ["public token from a variable", ", gamePushPublicToken: token"],
    ["members out of order", ", gamePushPublicToken: 'vVMwyT51ffktwvnINjYFkstEEhbKQgc7', gamePushProjectId: '30356'"],
    ["a member nobody declared", ", gamePushSecretKey: 'leaked'"],
  ]) {
    assert.throws(
      () => validateWebArtifact({ ...member(extra)(t), studioRoot }),
      /invalid executable.*PLATFORM_SDK_CONFIG/i,
      label,
    );
  }
});

test("a numbered game names its artifact by version and may ship licence notices", (t) => {
  const item = fixture(t);
  const gameJson = join(item.gameDir, "game.json");
  write(gameJson, `${JSON.stringify({ ...JSON.parse(readFileSync(gameJson, "utf8")), version: "1.2.3" })}\n`);
  write(join(item.artifactDir, "THIRD_PARTY_NOTICES.txt"), "OFL\n");
  const result = packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "out") });
  assert.match(result.zipPath.replaceAll("\\", "/"), /\/test-game-itch-v1\.2\.3-[0-9a-f]{16}\.zip$/);
  assert.equal(readPackageZip(readFileSync(result.zipPath)).get("THIRD_PARTY_NOTICES.txt").toString("utf8"), "OFL\n");

  write(gameJson, `${JSON.stringify({ ...JSON.parse(readFileSync(gameJson, "utf8")), version: "1.2" })}\n`);
  assert.throws(() => packageWebArtifact({ ...item, studioRoot, outDir: join(item.root, "bad") }), /game identity is invalid/);
});
