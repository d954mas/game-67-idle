import assert from "node:assert/strict";
import test from "node:test";

import { analyzeNtpackBuffer, formatAnalysisText, parseArgs } from "../ntpack_cli.mjs";

import { buildPack } from "./ntpack_fixture.mjs";

test("analyzeNtpackBuffer reports unique entries, exact raw totals, and isolated Brotli", () => {
  const pack = buildPack([
    { id: 0x1n, type: 4, data: new Uint8Array(100).fill(7) },
    { id: 0x2n, type: 3, data: new Uint8Array(40).fill(3) },
    { id: 0x3n, type: 4, aliasOf: 0 },
  ]);
  const names = new Map([
    ["0000000000000001", "assets/large.mesh"],
    ["0000000000000002", "assets/small.shader"],
    ["0000000000000003", "assets/large-alias.mesh"],
  ]);

  const result = analyzeNtpackBuffer(pack, { names, quality: 4 });

  assert.equal(result.fileBytes, pack.length);
  assert.equal(result.entryCount, 3);
  assert.equal(result.uniqueEntryCount, 2);
  assert.equal(result.payloadBytes, 140);
  assert.equal(result.overheadBytes, pack.length - 140);
  assert.ok(result.packBrotliBytes > 0);
  assert.deepEqual(result.entries.map((entry) => entry.name), [
    "assets/large.mesh",
    "assets/small.shader",
  ]);
  assert.ok(result.entries.every((entry) => entry.brotliBytes > 0));
  assert.deepEqual(result.byType.map((row) => [row.type, row.count, row.rawBytes]), [
    ["BLOB", 1, 100],
    ["SHADER", 1, 40],
  ]);
});

test("CLI args expose reusable JSON and human report controls", () => {
  assert.deepEqual(
    parseArgs(["build/pack/cosmetics.ntpack", "--names", "src/generated/cosmetics.h", "--quality", "9", "--limit", "7", "--json"]),
    {
      packPath: "build/pack/cosmetics.ntpack",
      namesPath: "src/generated/cosmetics.h",
      quality: 9,
      limit: 7,
      json: true,
    },
  );
  assert.throws(() => parseArgs([]), /usage:/);
  assert.throws(() => parseArgs(["a.ntpack", "--quality", "12"]), /quality/);
});

test("human report labels per-entry Brotli as an isolated estimate", () => {
  const report = formatAnalysisText({
    packPath: "cosmetics.ntpack",
    quality: 11,
    fileBytes: 1000,
    packBrotliBytes: 300,
    payloadBytes: 900,
    overheadBytes: 100,
    entryCount: 1,
    uniqueEntryCount: 1,
    byType: [{ type: "MESH", count: 1, rawBytes: 900, brotliBytes: 250 }],
    entries: [{ name: "assets/hat.glb", type: "MESH", rawBytes: 900, brotliBytes: 250, detail: "" }],
  }, { limit: 20 });

  assert.match(report, /Brotli q11 per entry is isolated/);
  assert.match(report, /assets\/hat\.glb/);
});
