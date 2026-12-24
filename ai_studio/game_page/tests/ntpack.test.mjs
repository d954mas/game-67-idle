import assert from "node:assert/strict";
import test from "node:test";
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { tmpdir } from "node:os";

import { atlasInfo, fontInfo, hashHex, parseNameHeader, parseNtpack, textureInfo } from "../ntpack.mjs";
import { getPackDump, getPackEntryData, getPackEntryDetail } from "../ops.mjs";

import { packChecksum, readPackIndex } from "../../game_tools/ntpack_format.mjs";
import { buildPack } from "./ntpack_fixture.mjs";

test("checksum matches the low words of XXH64 seed-zero vectors", () => {
  assert.equal(packChecksum(Buffer.from("12345678hello")), 0x889f6da3);
  assert.equal(packChecksum(Buffer.from("12345678The quick brown fox jumps over the lazy dog")), 0x1fda71bc);
});

test("index preserves 64-bit identities, rejects excessive counts and validates empty packs", () => {
  const key = 0xffffffffffffffffn;
  const pack = buildPack([{ id: key, type: 4, data: new Uint8Array(3) }]);
  assert.equal(readPackIndex(pack.buffer).entries[0].key, key);
  assert.throws(() => readPackIndex(pack, { maxAssetCount: 0 }), /count exceeds/);
  assert.deepEqual(readPackIndex(buildPack([])).entries, []);
});

function rawTexture(width, height) {
  const header = new Uint8Array(28 + width * height * 4);
  const view = new DataView(header.buffer);
  view.setUint32(0, 0x58455454, true);
  view.setUint16(4, 3, true);
  view.setUint16(6, 1, true);
  view.setUint32(8, width, true);
  view.setUint32(12, height, true);
  view.setUint16(16, 1, true);
  view.setUint8(18, 0);
  view.setUint32(24, width * height * 4, true);
  return header;
}

test("parseNtpack reads entries, texture tags, duplicates, and the type summary", () => {
  const pack = buildPack([
    { id: 0x1111n, type: 2, data: rawTexture(2, 2) },
    { id: 0x2222n, type: 4, data: new Uint8Array(100).fill(7) },
    { id: 0x3333n, type: 4, aliasOf: 1 },
  ]);
  const names = new Map([[hashHex(0x1111n), "assets/textures/tile.png"]]);
  const dump = parseNtpack(pack, { names });

  assert.equal(dump.header.version, 5);
  assert.equal(dump.header.assetCount, 3);
  assert.equal(dump.entries[0].name, "assets/textures/tile.png");
  assert.equal(dump.entries[0].typeTag, "TEX|RAW");
  assert.equal(dump.entries[1].typeTag, "BLOB");
  assert.equal(dump.entries[1].name, `...${hashHex(0x2222n).slice(-12)}`);
  assert.equal(dump.entries[2].dupOfIndex, 1);
  assert.ok(dump.entries[0].gzBytes > 0);
  assert.deepEqual(dump.summary.BLOB, { count: 2, bytes: 100, dupCount: 1 });
});

test("parseNtpack rejects wrong magic and wrong version", () => {
  assert.throws(() => parseNtpack(new Uint8Array(64)), /bad magic/);
  const pack = buildPack([{ id: 1n, type: 4, data: new Uint8Array(4) }]);
  new DataView(pack.buffer).setUint16(8, 9, true);
  new DataView(pack.buffer).setUint32(4, packChecksum(pack), true);
  assert.throws(() => parseNtpack(pack), /unsupported pack version 9/);
});

test("parseNtpack identifies animation assets from the current pack format", () => {
  const pack = buildPack([
    { id: 1n, type: 7, data: new Uint8Array(4) },
    { id: 2n, type: 8, data: new Uint8Array(4) },
    { id: 3n, type: 9, data: new Uint8Array(4) },
  ]);
  const dump = parseNtpack(pack, { gzip: false });
  assert.deepEqual(dump.entries.map((entry) => entry.typeName), ["SKELETON", "SKIN", "CLIP"]);
  assert.deepEqual(dump.entries.map((entry) => entry.typeTag), ["SKELETON", "SKIN", "CLIP"]);
  assert.deepEqual(Object.keys(dump.summary), ["SKELETON", "SKIN", "CLIP"]);
});

test("malformed counts stay inside the buffer instead of throwing", () => {
  const atlasBytes = syntheticAtlas();
  new DataView(atlasBytes.buffer).setUint16(8, 65535, true);
  const atlas = atlasInfo(new DataView(atlasBytes.buffer), 0, atlasBytes.length, new Map());
  assert.ok(atlas.pages.length < 65535, "page walk must stop at the buffer edge");

  const fontBytes = syntheticFont();
  new DataView(fontBytes.buffer).setUint16(50, 65535, true);
  const font = fontInfo(new DataView(fontBytes.buffer), 0, fontBytes.length);
  assert.deepEqual(font.glyphs[0].contours, [], "corrupt point count must yield no contours, not a crash");
});

test("duplicate entries share one gzip measurement and truncation fails verification", () => {
  const pack = buildPack([
    { id: 0x1n, type: 4, data: new Uint8Array(64).fill(9) },
    { id: 0x2n, type: 4, aliasOf: 0 },
  ]);
  const dump = parseNtpack(pack);
  assert.equal(dump.entries[0].gzBytes, dump.entries[1].gzBytes);

  const short = pack.slice(0, pack.length - 4);
  assert.throws(() => parseNtpack(short), /checksum mismatch/);
});

test("checksum covers the manifest and payload, including subarray inputs", () => {
  const pack = buildPack([{ id: 1n, type: 4, data: new Uint8Array(16) }]);
  const bytes = Buffer.concat([Buffer.alloc(3), pack, Buffer.alloc(3)]).subarray(3, -3);
  assert.equal(parseNtpack(bytes).entries[0].offset, 32);
  for (const at of [8, 12, 39, 47]) {
    const damaged = bytes.map((v, i) => i === at ? v ^ 1 : v);
    assert.throws(() => parseNtpack(damaged), /checksum mismatch/);
  }
});

test("valid checksum does not excuse malformed ranges and alias ownership", () => {
  const pack = buildPack([{ id: 1n, type: 4, data: new Uint8Array(8) }, { id: 2n, type: 4, aliasOf: 0 }]);
  for (const [at, value, error] of [[10, 5, /table/], [20, 0, /range/], [20, 53, /range/],
    [24, 9, /range/], [28, 1, /owner/], [50, 3, /alias/]]) {
    const data = Buffer.from(pack);
    data.writeUInt16LE(value, at);
    data.writeUInt32LE(packChecksum(data), 4);
    assert.throws(() => parseNtpack(data), error);
  }
});

test("parseNameHeader maps generated hash defines to asset paths", () => {
  const names = parseNameHeader([
    "#define ASSET_TEX ((nt_hash64_t){0x4B6889C73ADCB47AULL}) /* assets/tex.png */",
    "#define NOT_AN_ASSET 7",
  ].join("\n"));
  assert.equal(names.get("4B6889C73ADCB47A"), "assets/tex.png");
  assert.equal(names.size, 1);
});

function syntheticAtlas() {
  const bytes = new Uint8Array(32 + 8 + 48 + 4 * 12 + 6 * 2);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, 0x534c5441, true);
  view.setUint16(4, 9, true);
  view.setUint16(6, 1, true);
  view.setUint16(8, 1, true);
  view.setUint32(12, 32 + 8 + 48, true);
  view.setUint32(16, 4, true);
  view.setUint32(20, 32 + 8 + 48 + 48, true);
  view.setUint32(24, 6, true);
  view.setFloat32(28, 0.5, true);
  view.setBigUint64(32, 0xaabbn, true);
  const region = 40;
  view.setBigUint64(region, 0x1234n, true);
  view.setUint16(region + 24, 32, true);
  view.setUint16(region + 26, 16, true);
  view.setFloat32(region + 16, 0.5, true);
  view.setFloat32(region + 20, 0.25, true);
  view.setUint8(region + 32, 4);
  view.setUint8(region + 33, 6);
  view.setUint8(region + 34, 0);
  view.setUint16(region + 38, 3, true);
  const vertexBase = region + 48;
  [[0, 0, 0, 0], [32, 0, 65535, 0], [32, 16, 65535, 65535], [0, 16, 0, 65535]].forEach(([x, y, u, v], index) => {
    const at = vertexBase + index * 8;
    view.setFloat32(at, x * 0.5, true);
    view.setFloat32(at + 4, y * 0.5, true);
    const uv = vertexBase + 4 * 8 + index * 4;
    view.setUint16(uv, u, true);
    view.setUint16(uv + 2, v, true);
  });
  return bytes;
}

test("atlasInfo reads pages, regions, and normalized vertices", () => {
  const bytes = syntheticAtlas();
  const view = new DataView(bytes.buffer);
  const names = new Map([[hashHex(0x1234n), "ui/button"], [hashHex(0xaabbn), "ui/tex0"]]);
  const atlas = atlasInfo(view, 0, bytes.length, names);
  assert.equal(atlas.version, 9);
  assert.equal(atlas.inversePixelsPerUnit, 0.5);
  assert.deepEqual(atlas.pages, [{ resourceId: hashHex(0xaabbn), name: "ui/tex0" }]);
  assert.equal(atlas.regions[0].name, "ui/button");
  assert.deepEqual([atlas.regions[0].sourceW, atlas.regions[0].sourceH], [32, 16]);
  assert.deepEqual([atlas.regions[0].vertexCount, atlas.regions[0].indexCount, atlas.regions[0].pageIndex], [4, 6, 0]);
  assert.deepEqual(atlas.regions[0].slice9, [3, 0, 0, 0]);
  assert.equal(atlas.vertices.length, 4);
  assert.deepEqual(atlas.vertices[2], { x: 16, y: 8, u: 1, v: 1 });
});

function syntheticFont() {
  // One glyph "A": one square contour, 4 on-curve points, no kerns.
  const data = new Uint8Array([
    1, 0, // contour_count = 1
    4, 0, // point_count = 4
    0x0f, 0, // on-curve mask, 2-byte aligned
    0, 0, 0, 0, // first point (0, 0)
    20, 0, // delta (20, 0)
    0, 20, // delta (0, 20)
    0x80, 0xec, 0xff, 0, // delta x via sentinel: -20, delta y 0
  ]);
  const bytes = new Uint8Array(24 + 24 + data.length);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, 0x544e4f46, true);
  view.setUint16(4, 5, true);
  view.setUint16(6, 1, true);
  view.setUint16(8, 1000, true);
  view.setInt16(10, 800, true);
  view.setInt16(12, -200, true);
  view.setUint32(24, 65, true); // codepoint 'A'
  view.setUint32(28, 48, true); // data_offset
  view.setInt16(32, 500, true); // advance
  bytes.set(data, 48);
  return bytes;
}

test("fontInfo decodes charset and varlen contour points", () => {
  const bytes = syntheticFont();
  const font = fontInfo(new DataView(bytes.buffer), 0, bytes.length);
  assert.equal(font.glyphCount, 1);
  assert.equal(font.charset, "A");
  assert.deepEqual(font.glyphs[0].contours, [[
    { x: 0, y: 0, on: 1 },
    { x: 20, y: 0, on: 1 },
    { x: 20, y: 20, on: 1 },
    { x: 0, y: 20, on: 1 },
  ]]);
});

test("getPackEntryDetail and data serve typed details from a pack", (t) => {
  const root = mkdtempSync(join(tmpdir(), "game-page-entry-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  mkdirSync(join(root, "games", "private"), { recursive: true });
  const gameRel = "games/alpha-game";
  const write = (rel, content) => {
    mkdirSync(dirname(join(root, rel)), { recursive: true });
    writeFileSync(join(root, rel), content);
  };
  write(`${gameRel}/game.json`, JSON.stringify({
    schema: "ai_studio.game.v1", id: "alpha-game", title: "Alpha", storageNamespace: "alpha-game",
  }));
  write(`${gameRel}/dependencies.json`, JSON.stringify({
    schema: "ai_studio.game.dependencies.v3",
    engine: { source: "engine", version: "0.1.0", revision: "0".repeat(40), compatibility: "test" },
    features: [], compatibility: "test",
  }));
  const pack = buildPack([
    { id: 0x10n, type: 2, data: rawTexture(2, 2) },
    { id: 0x20n, type: 5, data: syntheticFont() },
    { id: 0x30n, type: 6, data: syntheticAtlas() },
  ]);
  write(`${gameRel}/build/dev/pack/game.ntpack`, pack);

  const texture = getPackEntryDetail(root, "alpha-game", "build/dev/pack/game.ntpack", 0);
  assert.equal(texture.kind, "texture");
  assert.deepEqual([texture.texture.width, texture.texture.height], [2, 2]);
  const font = getPackEntryDetail(root, "alpha-game", "build/dev/pack/game.ntpack", 1);
  assert.equal(font.font.charset, "A");
  const atlas = getPackEntryDetail(root, "alpha-game", "build/dev/pack/game.ntpack", 2);
  assert.equal(atlas.atlas.regions.length, 1);

  const data = getPackEntryData(root, "alpha-game", "build/dev/pack/game.ntpack", 0);
  assert.equal(data.bytes.length, rawTexture(2, 2).length);
  assert.equal(getPackEntryDetail(root, "alpha-game", "build/dev/pack/game.ntpack", 9), null);
});

test("textureInfo reads the 28-byte texture header", () => {
  const bytes = rawTexture(4, 2);
  const info = textureInfo(new DataView(bytes.buffer), 0, bytes.length);
  assert.deepEqual([info.width, info.height, info.compression, info.format], [4, 2, 0, 1]);
});

test("getPackDump serves a confined pack with names and rejects escapes", (t) => {
  const root = mkdtempSync(join(tmpdir(), "game-page-pack-"));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  mkdirSync(join(root, "games", "private"), { recursive: true });
  const gameRel = "games/alpha-game";
  const write = (rel, content) => {
    mkdirSync(dirname(join(root, rel)), { recursive: true });
    writeFileSync(join(root, rel), content);
  };
  write(`${gameRel}/game.json`, JSON.stringify({
    schema: "ai_studio.game.v1", id: "alpha-game", title: "Alpha", storageNamespace: "alpha-game",
  }));
  write(`${gameRel}/dependencies.json`, JSON.stringify({
    schema: "ai_studio.game.dependencies.v3",
    engine: { source: "engine", version: "0.1.0", revision: "0".repeat(40), compatibility: "test" },
    features: [], compatibility: "test",
  }));
  const pack = buildPack([{ id: 0x4b6889c73adcb47an, type: 4, data: new Uint8Array(16).fill(3) }]);
  write(`${gameRel}/build/dev/pack/game.ntpack`, pack);
  write(`${gameRel}/src/generated/game.h`, "#define A ((nt_hash64_t){0x4B6889C73ADCB47AULL}) /* assets/blob.bin */");
  write("secret.ntpack", pack);

  const dump = getPackDump(root, "alpha-game", "build/dev/pack/game.ntpack");
  assert.equal(dump.schema, "ai_studio.game_page.pack.v1");
  assert.equal(dump.entries[0].name, "assets/blob.bin");
  assert.equal(dump.pack.namesFrom, "src/generated/game.h");

  assert.equal(getPackDump(root, "alpha-game", "../../secret.ntpack"), null);
  assert.equal(getPackDump(root, "alpha-game", "game.json"), null);
  assert.equal(getPackDump(root, "missing", "build/dev/pack/game.ntpack"), null);
});
