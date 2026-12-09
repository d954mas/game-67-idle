import assert from "node:assert/strict";
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import test from "node:test";

import { SDK_ENV, findSteamworksSdk, sdkRequiredFiles, steamBuildOptions } from "../steam_sdk.mjs";

const PLATFORM = { platform: "win32", arch: "x64" };

function scratch(t) {
  const dir = mkdtempSync(join(tmpdir(), "steam-sdk-"));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  return dir;
}

function fakeSdk(dir, { skip = [] } = {}) {
  for (const file of sdkRequiredFiles(PLATFORM.platform, PLATFORM.arch)) {
    if (skip.includes(file)) continue;
    mkdirSync(dirname(join(dir, file)), { recursive: true });
    writeFileSync(join(dir, file), "");
  }
  return resolve(dir);
}

const find = (options) => findSteamworksSdk({ ...PLATFORM, env: {}, ...options });

test("an explicit folder wins over the env var and discovery", (t) => {
  const root = scratch(t);
  const flag = fakeSdk(join(root, "flag"));
  const env = fakeSdk(join(root, "env"));
  fakeSdk(join(root, "develop", "steamworks_sdk_165", "sdk"));
  const roots = [join(root, "develop")];
  assert.deepEqual(find({ explicit: flag, env: { [SDK_ENV]: env }, roots }), { dir: flag, source: "flag" });
  assert.deepEqual(find({ env: { [SDK_ENV]: env }, roots }), { dir: env, source: "env" });
  assert.equal(find({ env: { [SDK_ENV]: "" }, roots }).source, "discovered");
});

test("discovery picks the newest complete SDK across roots", (t) => {
  const root = scratch(t);
  fakeSdk(join(root, "a", "steamworks_sdk_160", "sdk"));
  const newest = fakeSdk(join(root, "b", "steamworks_sdk_165", "sdk"));
  fakeSdk(join(root, "a", "steamworks_sdk_170", "sdk"), { skip: ["redistributable_bin/win64/steam_api64.dll"] });
  fakeSdk(join(root, "a", "steamworks_sdk_99", "sdk"));
  mkdirSync(join(root, "a", "steamworks_sdk_extra"));
  const roots = [join(root, "a"), join(root, "b"), join(root, "absent")];
  assert.deepEqual(find({ roots }), { dir: newest, source: "discovered" });
});

test("a named folder missing a platform file fails instead of falling back", (t) => {
  const root = scratch(t);
  const broken = fakeSdk(join(root, "broken"), { skip: ["redistributable_bin/win64/steam_api64.lib"] });
  fakeSdk(join(root, "develop", "steamworks_sdk_165", "sdk"));
  assert.throws(() => find({ env: { [SDK_ENV]: broken }, roots: [join(root, "develop")] }),
    (error) => error.message.startsWith(`${SDK_ENV}='${broken}'`) && error.message.includes("steam_api64.lib"));
  assert.throws(() => find({ explicit: join(root, "nowhere") }), /--steam-sdk='.*' is not a usable Steamworks SDK/);
});

test("no SDK anywhere names where to unpack it and the env var", (t) => {
  const root = scratch(t);
  fakeSdk(join(root, "steamworks_sdk_157", "sdk"));
  assert.throws(() => find({ roots: [root] }), (error) =>
    error.message.includes("steamworks_sdk_<version>/sdk") && error.message.includes(SDK_ENV) &&
    error.message.includes("older than 1.58"));
});

test("build options separate the Steam tree and keep the standard tree a stub", (t) => {
  const root = scratch(t);
  const sdk = fakeSdk(join(root, "steamworks_sdk_165", "sdk"));
  const options = { ...PLATFORM, env: {}, roots: [root] };
  assert.deepEqual(steamBuildOptions(["--release"], options),
    { args: ["--release"], sdk: null, cmakeFlags: ["-DSTEAMWORKS_SDK_DIR="], buildDirPrefix: "" });
  const steam = steamBuildOptions(["--steam", "--release"], options);
  assert.deepEqual(steam, { args: ["--release"], sdk, cmakeFlags: [`-DSTEAMWORKS_SDK_DIR=${sdk.replaceAll("\\", "/")}`], buildDirPrefix: "steam-" });
  assert.equal(steamBuildOptions(["--devapi", "--steam-sdk", sdk], { ...options, roots: [] }).sdk, sdk);
  assert.throws(() => steamBuildOptions(["--steam-sdk"], options), /expects the SDK's sdk folder/);
});
