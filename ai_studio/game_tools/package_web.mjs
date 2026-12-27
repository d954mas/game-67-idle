#!/usr/bin/env node

import {
  existsSync,
  lstatSync,
  readFileSync,
  readdirSync,
  realpathSync,
  statSync,
} from "node:fs";
import { createHash } from "node:crypto";
import { basename, isAbsolute, join, relative, resolve, sep } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { spawnSync } from "node:child_process";
import { gzipSync } from "node:zlib";

import { createZip, readZip } from "../core_harness/tool_lib/zip_store.mjs";
import { findStudioRoot } from "./lib/studio_root.mjs";
import { usesPackInputReceipt } from "./lib/game_release_input_receipt.mjs";
import { createRuntimeBuildRecord, runtimeBuildWitness, validateRuntimeBuildRecord } from "./lib/runtime_build.mjs";
import { publishWebRelease } from "./lib/release_package.mjs";
import { gameAssetPackDeclaration, readGameAssetPacks, validateGameAssetPackFiles, validateGameAssetPacks } from "./lib/game_asset_packs.mjs";

const DEFAULT_STUDIO_ROOT = resolve(fileURLToPath(new URL("../..", import.meta.url)));
const { inspectPlatformSdkArtifact } = await import(pathToFileURL(join(
  DEFAULT_STUDIO_ROOT,
  "features",
  "platform-sdk",
  "scripts",
  "artifact_tools.mjs",
)).href);
const { compileProfileForTarget, portalTargetNames } = await import(pathToFileURL(join(
  DEFAULT_STUDIO_ROOT,
  "features",
  "platform-sdk",
  "publish-targets",
  "target_config.mjs",
)).href);

const TARGETS = new Set(portalTargetNames());
const SOURCE_EXTENSIONS = /\.(?:c|cc|cpp|cxx|h|hh|hpp|cmake|py|ts|map|pdb|obj|o)$/i;
const DEVAPI_MARKERS = ["window.__devapi", "--devapi", "wasm-devapi", "GAME_DEVAPI_ENABLED"];
const AUDIO_SMOKE_MARKERS = [
  "game_audio_play_cue",
  "game_audio_play_music",
  "game_audio_stop_music",
  "game_audio_set_enabled",
  "game_audio_set_paused",
];
const RELEASE_FORBIDDEN_TEXT_MARKERS = [...DEVAPI_MARKERS, ...AUDIO_SMOKE_MARKERS];
const REVISION = /^[0-9a-f]{40}$/;
const ENGINE_VERSION = /^[0-9a-f]{8}$/;
const SHA256 = /^[0-9a-f]{64}$/;
const SEMVER = /^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?$/;
const WASM_MAGIC = Buffer.from([0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00]);
const WASM_FORBIDDEN_MARKERS = [
  "nt_devapi",
  "__devapi",
  "debug_test",
  "sourceMappingURL",
  ".debug_",
  ...AUDIO_SMOKE_MARKERS,
];
const PLATFORM_MODULE_PATHS = [
  "platform-sdk.js",
  "platform-sdk-adapter.js",
];
const PLATFORM_DIAGNOSTICS_VERSION = [3, 0, 0];

function isSelectedReleaseProfile(profile, target, adapter) {
  return profile?.target === target && profile.adapter === adapter
    && ["wasm-release", "wasm-release-asserts"].includes(profile.preset) && profile.debugUi === false
    && profile.devapi === false && profile.analytics === false
    && profile.eventsLogMirror === false;
}

const slash = (value) => String(value || "").replaceAll("\\", "/");
const sha256 = (bytes) => createHash("sha256").update(bytes).digest("hex");
const jsonBytes = (value) => Buffer.from(`${JSON.stringify(value, null, 2)}\n`, "utf8");

function readJson(path, label) {
  let value;
  try { value = JSON.parse(readFileSync(path, "utf8").replace(/^\uFEFF/, "")); }
  catch (error) { throw new Error(`${label} is not valid JSON: ${error.message}`); }
  if (!value || typeof value !== "object" || Array.isArray(value)) throw new Error(`${label} must be an object`);
  return value;
}

function exactKeys(value, keys, label) {
  if (JSON.stringify(Object.keys(value).sort()) !== JSON.stringify([...keys].sort())) throw new Error(`${label} has unexpected fields`);
}

// version is optional: a game that numbers its releases gets it in the artifact name.
export function validateIdentity(identity) {
  exactKeys(identity, ["schema", "id", "title", "storageNamespace", ...("version" in identity ? ["version"] : [])], "game identity");
  if (identity.schema !== "ai_studio.game.v1" || !/^[a-z][a-z0-9-]*$/.test(identity.id)
      || !String(identity.title || "").trim() || !/^[a-z][a-z0-9-]*$/.test(identity.storageNamespace)
      || ("version" in identity && !/^\d+\.\d+\.\d+$/.test(identity.version || ""))) {
    throw new Error("game identity is invalid");
  }
  return identity;
}

function validateManifestGame(game, label) {
  exactKeys(game, ["id", "title", "storageNamespace"], label);
  if (!/^[a-z][a-z0-9-]*$/.test(game.id || "") || !String(game.title || "").trim()
      || !/^[a-z][a-z0-9-]*$/.test(game.storageNamespace || "")) throw new Error(`${label} is invalid`);
  return game;
}

/* A feature is identified by its declared version, which its own feature.json has to
   match. The engine is identified by its revision: it is a submodule, so the gitlink is
   the authoritative record, and its version is that revision's eight-character prefix. */
function validateDependencyRow(row, label, feature = false) {
  exactKeys(row, feature ? ["id", "source", "version", "compatibility"] : ["source", "version", "revision", "compatibility"], label);
  if (feature && !/^[a-z][a-z0-9-]*$/.test(row.id || "")) throw new Error(`${label} id is invalid`);
  const versionValid = feature ? SEMVER.test(row.version || "") : ENGINE_VERSION.test(row.version || "");
  if (!String(row.source || "").trim() || !versionValid
      || !String(row.compatibility || "").trim()) throw new Error(`${label} version record is invalid`);
  if (!feature && !REVISION.test(row.revision || "")) throw new Error(`${label} revision is invalid`);
  if (!feature && !row.revision.startsWith(row.version)) throw new Error(`${label} version prefix ${row.version} does not match revision ${row.revision}`);
}

export function validateDependencies(dependencies) {
  exactKeys(dependencies, ["schema", "engine", "features", "compatibility"], "dependencies");
  if (dependencies.schema !== "ai_studio.game.dependencies.v3" || !Array.isArray(dependencies.features)
      || !String(dependencies.compatibility || "").trim()) throw new Error("dependencies record is invalid");
  validateDependencyRow(dependencies.engine, "engine dependency");
  const ids = new Set();
  for (const feature of dependencies.features) {
    validateDependencyRow(feature, `feature dependency ${feature?.id || "<unknown>"}`, true);
    if (ids.has(feature.id)) throw new Error(`duplicate feature dependency: ${feature.id}`);
    ids.add(feature.id);
  }
  return dependencies;
}

function requirePlatformSdkDependency(dependencies) {
  const candidates = dependencies.features.filter((feature) => feature.id === "platform-sdk" || feature.source === "features/platform-sdk");
  if (candidates.length !== 1 || candidates[0].id !== "platform-sdk" || candidates[0].source !== "features/platform-sdk") {
    throw new Error("web packaging requires exactly one canonical platform-sdk dependency");
  }
}

function platformSdkDependency(dependencies) {
  requirePlatformSdkDependency(dependencies);
  return dependencies.features.find((feature) => feature.id === "platform-sdk");
}

function versionAtLeast(version, minimum) {
  const match = /^(\d+)\.(\d+)\.(\d+)/.exec(String(version || ""));
  if (!match) return false;
  return match.slice(1).map(Number).some((value, index) => {
    if (minimum.slice(0, index).some((prior, priorIndex) => Number(match[priorIndex + 1]) !== prior)) return false;
    return value > minimum[index];
  }) || minimum.every((value, index) => Number(match[index + 1]) === value);
}

function requiresPlatformDiagnostics(dependencies) {
  return Boolean(dependencies) && versionAtLeast(platformSdkDependency(dependencies).version, PLATFORM_DIAGNOSTICS_VERSION);
}

function defaultGit(cwd, args) {
  const safe = resolve(cwd).replaceAll("\\", "/");
  return spawnSync("git", ["-c", `safe.directory=${safe}`, ...args], {
    cwd, encoding: "utf8", shell: false,
  });
}

function gitText(git, cwd, args, label) {
  const result = git(cwd, args);
  if (result?.error || result?.status !== 0) throw new Error(`${label}: ${result?.error?.message || result?.stderr || "git failed"}`);
  return String(result.stdout || "").trim();
}

function confinedSource(root, source, expected, label) {
  if (source !== expected || source.includes("\\") || isAbsolute(source) || source.split("/").some((part) => !part || part === "." || part === "..")) {
    throw new Error(`${label} dependency source must be exactly ${expected}`);
  }
  const candidate = resolve(root, ...source.split("/"));
  if (!existsSync(candidate)) throw new Error(`${label} dependency source is missing: ${source}`);
  if (lstatSync(candidate).isSymbolicLink()) throw new Error(`${label} dependency source cannot be a symlink: ${source}`);
  const realRoot = realpathSync(root);
  const realCandidate = realpathSync(candidate);
  const rel = relative(realRoot, realCandidate);
  if (!rel || rel === ".." || rel.startsWith(`..${sep}`) || isAbsolute(rel)) throw new Error(`${label} dependency source escapes the authoritative root`);
  return realCandidate;
}

export function verifyDependencySources({ studioRoot, dependencies, git = defaultGit, cleanliness = "require" }) {
  const root = realpathSync(resolve(studioRoot));
  // "warn" keeps identity/version proof hard but lets an iteration gate run
  // over a dirty engine/feature tree; release lanes never pass it.
  const cleanlinessGap = (message) => {
    if (cleanliness !== "warn") throw new Error(message);
    console.warn(`WARNING: ${message} (iteration mode; package/verify still require a clean tree)`);
  };
  validateDependencies(dependencies);
  requirePlatformSdkDependency(dependencies);
  const studioRevision = gitText(git, root, ["rev-parse", "HEAD"], "Studio dependency revision is unavailable").toLowerCase();
  if (!REVISION.test(studioRevision)) throw new Error("Studio dependency revision is invalid");

  const engine = dependencies.engine;
  const engineRoot = confinedSource(root, engine.source, "external/neotolis-engine", "engine");
  const engineRevision = gitText(git, engineRoot, ["rev-parse", "HEAD"], "engine dependency revision is unavailable").toLowerCase();
  if (engineRevision !== engine.revision) throw new Error(`engine dependency revision mismatch: expected ${engine.revision}, found ${engineRevision}`);
  // The engine has no SemVer; its version is the commit prefix nt_version_engine() reports.
  const actualEngineVersion = engineRevision.slice(0, 8);
  if (actualEngineVersion !== engine.version) throw new Error(`engine dependency version mismatch: expected ${engine.version}, found ${actualEngineVersion}`);
  const gitlink = gitText(git, root, ["ls-tree", "HEAD", "--", engine.source], "engine gitlink is unavailable");
  if (!new RegExp(`^160000 commit ${engine.revision}\\t${engine.source.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")}$`).test(gitlink)) {
    cleanlinessGap("engine dependency revision does not match the authoritative Studio gitlink");
  }
  if (gitText(git, engineRoot, ["status", "--porcelain=v1", "--untracked-files=all"], "engine cleanliness is unavailable")) {
    cleanlinessGap("engine dependency source is dirty");
  }

  for (const feature of dependencies.features) {
    const featureRoot = confinedSource(root, feature.source, `features/${feature.id}`, `feature ${feature.id}`);
    const metadata = readJson(join(featureRoot, "feature.json"), `feature ${feature.id} metadata`);
    if (metadata.id !== feature.id) throw new Error(`feature dependency id mismatch: expected ${feature.id}, found ${metadata.id || "missing"}`);
    if (metadata.version !== feature.version) throw new Error(`feature ${feature.id} version mismatch: expected ${feature.version}, found ${metadata.version || "missing"}`);
    if (gitText(git, root, ["status", "--porcelain=v1", "--untracked-files=all", "--", feature.source], `feature ${feature.id} cleanliness is unavailable`)) {
      cleanlinessGap(`feature ${feature.id} dependency source is dirty`);
    }
  }
  return { studioRevision, engineRevision };
}

const NOTICES_FILE = "THIRD_PARTY_NOTICES.txt";

function targetManifest(studioRoot, target) {
  if (!TARGETS.has(target)) throw new Error(`unknown package target: ${target} (use ${[...TARGETS].join("|")})`);
  const path = join(studioRoot, "features", "platform-sdk", "publish-targets", `${target}.json`);
  const value = readJson(path, `${target} publish manifest`);
  exactKeys(value, ["schema", "target", "platform_sdk", "required_files", "packaged_required_files", "optional_files", "zip_layout", "metadata", "sdk_policy", "validation_command"], `${target} publish manifest`);
  if (value.schema !== "ai_studio.publish_target.v1" || value.target !== target || !/^[a-z][a-z0-9-]*$/.test(value.platform_sdk || "")
      || !Array.isArray(value.required_files) || value.required_files.length === 0
      || !Array.isArray(value.packaged_required_files) || value.packaged_required_files.length === 0
      || !Array.isArray(value.optional_files)) throw new Error(`${target} publish manifest is invalid`);
  const normalizePaths = (paths, label) => {
    if (paths.some((path) => typeof path !== "string" || path.includes("\\"))) throw new Error(`${target} publish manifest ${label} are invalid`);
    const normalized = paths.map((path) => slash(path));
    if (new Set(normalized).size !== normalized.length || normalized.some((path) => !path || path.startsWith("/") || /^[A-Za-z]:/.test(path)
        || path.split("/").some((part) => !part || part === "." || part === ".."))) throw new Error(`${target} publish manifest ${label} are invalid`);
    return normalized;
  };
  const required = normalizePaths(value.required_files, "required_files");
  const packagedRequired = normalizePaths(value.packaged_required_files, "packaged_required_files");
  const optional = normalizePaths(value.optional_files, "optional_files");
  // Licence notices for shipped assets (OFL fonts) may ride in any web root.
  if (!optional.includes(NOTICES_FILE)) optional.push(NOTICES_FILE);
  if (optional.some((path) => required.includes(path))) throw new Error(`${target} publish manifest optional_files overlap required_files`);
  if (optional.some((path) => packagedRequired.includes(path))) {
    throw new Error(`${target} publish manifest optional_files overlap packaged_required_files`);
  }
  return { ...value, required_files: required, packaged_required_files: packagedRequired, optional_files: optional };
}

function collectFiles(root) {
  const realRoot = realpathSync(root);
  const files = [];
  function visit(dir) {
    for (const name of readdirSync(dir).sort()) {
      const path = join(dir, name);
      const info = lstatSync(path);
      if (info.isSymbolicLink()) throw new Error(`artifact symlink is forbidden: ${slash(relative(root, path))}`);
      const real = realpathSync(path);
      const relReal = relative(realRoot, real);
      if (relReal === ".." || relReal.startsWith(`..${sep}`) || isAbsolute(relReal)) {
        throw new Error(`artifact path escapes its root: ${slash(relative(root, path))}`);
      }
      if (info.isDirectory()) visit(path);
      else if (info.isFile()) files.push(slash(relative(root, path)));
      else throw new Error(`unsupported artifact entry: ${slash(relative(root, path))}`);
    }
  }
  visit(root);
  return files;
}

function exactAllowlist(actual, required, optional = []) {
  const actualSet = new Set(actual);
  const folded = new Map(actual.map((path) => [path.toLowerCase(), path]));
  for (const path of required) {
    if (actualSet.has(path)) continue;
    if (folded.has(path.toLowerCase())) throw new Error(`case mismatch for required file ${path}: found ${folded.get(path.toLowerCase())}`);
    throw new Error(`missing required file: ${path}`);
  }
  for (const path of actual) {
    if (SOURCE_EXTENSIONS.test(path)) throw new Error(`source-only file is forbidden in final artifact: ${path}`);
    if (!required.includes(path) && !optional.includes(path)) throw new Error(`unexpected file in final artifact: ${path}`);
  }
}

function scriptAttributes(input) {
  const attributes = new Map();
  let offset = 0;
  while (offset < input.length) {
    while (/\s/.test(input[offset] || "")) offset += 1;
    if (offset >= input.length || input[offset] === "/") break;
    const start = offset;
    while (offset < input.length && !/[\s=/>]/.test(input[offset])) offset += 1;
    const name = input.slice(start, offset).toLowerCase();
    while (/\s/.test(input[offset] || "")) offset += 1;
    let value = "";
    if (input[offset] === "=") {
      offset += 1;
      while (/\s/.test(input[offset] || "")) offset += 1;
      const quote = input[offset] === "'" || input[offset] === '"' ? input[offset++] : "";
      const valueStart = offset;
      if (quote) while (offset < input.length && input[offset] !== quote) offset += 1;
      else while (offset < input.length && !/[\s>]/.test(input[offset])) offset += 1;
      value = input.slice(valueStart, offset);
      if (quote && input[offset] === quote) offset += 1;
    }
    if (name) attributes.set(name, value);
  }
  return attributes;
}

function lexBootstrapScript(source) {
  const tokens = [];
  const regexPrefixPunctuators = new Set(["(", "[", "{", ",", ";", ":", "=", "!", "?", "+", "-", "*", "%", "&", "|", "^", "~", "<", ">"]);
  const regexPrefixKeywords = new Set(["return", "throw", "case", "delete", "typeof", "void", "new", "in", "of", "yield", "await"]);
  let offset = 0;
  while (offset < source.length) {
    if (/\s/.test(source[offset])) { offset += 1; continue; }
    if (source.startsWith("//", offset)) {
      offset = source.indexOf("\n", offset + 2);
      if (offset === -1) break;
      continue;
    }
    if (source.startsWith("/*", offset)) {
      const end = source.indexOf("*/", offset + 2);
      if (end === -1) throw new Error("release HTML has an unterminated bootstrap comment");
      offset = end + 2;
      continue;
    }
    if (source[offset] === "/") {
      const previous = tokens.at(-1);
      const startsRegex = previous === undefined
        || (previous.type === "punctuator" && regexPrefixPunctuators.has(previous.value))
        || (previous.type === "identifier" && regexPrefixKeywords.has(previous.value));
      if (startsRegex) {
        const start = offset++;
        let escaped = false;
        let characterClass = false;
        let closed = false;
        while (offset < source.length) {
          const character = source[offset++];
          if (character === "\n" || character === "\r") break;
          if (escaped) { escaped = false; continue; }
          if (character === "\\") { escaped = true; continue; }
          if (character === "[") { characterClass = true; continue; }
          if (character === "]") { characterClass = false; continue; }
          if (character === "/" && !characterClass) { closed = true; break; }
        }
        if (!closed) throw new Error("release HTML has an unterminated bootstrap regular expression");
        while (/[A-Za-z]/.test(source[offset] || "")) offset += 1;
        tokens.push({ type: "regex", value: source.slice(start, offset) });
        continue;
      }
    }
    const quote = source[offset];
    if (quote === "'" || quote === '"' || quote === "`") {
      offset += 1;
      let value = "";
      let escaped = false;
      while (offset < source.length) {
        const character = source[offset++];
        if (character === quote && !escaped) break;
        if (character === "\\" && !escaped) { escaped = true; value += character; continue; }
        escaped = false;
        value += character;
      }
      tokens.push({ type: "string", value, quote });
      continue;
    }
    if (/[A-Za-z_$]/.test(source[offset])) {
      const start = offset++;
      while (/[A-Za-z0-9_$]/.test(source[offset] || "")) offset += 1;
      tokens.push({ type: "identifier", value: source.slice(start, offset) });
      continue;
    }
    tokens.push({ type: "punctuator", value: source[offset++] });
  }
  return tokens;
}

function tokenValuesAt(tokens, offset, expected) {
  return expected.every((value, index) => tokens[offset + index]?.value === value);
}

function executableScript(attributes) {
  if (!attributes.has("type")) return true;
  const type = String(attributes.get("type") || "").trim().toLowerCase().split(";", 1)[0].trim();
  return type === "" || type === "module" || [
    "text/javascript",
    "application/javascript",
    "text/ecmascript",
    "application/ecmascript",
  ].includes(type);
}

function braceDepths(tokens) {
  const depths = [];
  let depth = 0;
  for (let offset = 0; offset < tokens.length; offset += 1) {
    depths.push(depth);
    if (tokens[offset].value === "{") depth += 1;
    else if (tokens[offset].value === "}") depth = Math.max(0, depth - 1);
  }
  return depths;
}

function topLevelSequenceOffset(tokens, expected, start = 0) {
  const depths = braceDepths(tokens);
  for (let offset = start; offset < tokens.length; offset += 1) {
    if (depths[offset] === 0 && tokenValuesAt(tokens, offset, expected)) return offset;
  }
  return -1;
}

function liveTopLevelSequenceOffset(tokens, expected, start = 0) {
  const depths = braceDepths(tokens);
  const dead = deadTokenOffsets(tokens);
  for (let offset = start; offset < tokens.length; offset += 1) {
    if (depths[offset] === 0 && !dead.has(offset) && tokenValuesAt(tokens, offset, expected)) return offset;
  }
  return -1;
}

function matchingDelimiter(tokens, start, open, close) {
  if (tokens[start]?.value !== open) return -1;
  let depth = 0;
  for (let offset = start; offset < tokens.length; offset += 1) {
    if (tokens[offset].value === open) depth += 1;
    else if (tokens[offset].value === close && --depth === 0) return offset;
  }
  return -1;
}

function argumentSlices(tokens, open, close) {
  if (open < 0 || close <= open + 1) return [];
  const result = [];
  let start = open + 1;
  let parens = 0;
  let brackets = 0;
  let braces = 0;
  for (let offset = start; offset < close; offset += 1) {
    const value = tokens[offset].value;
    if (value === "(") parens += 1;
    else if (value === ")") parens -= 1;
    else if (value === "[") brackets += 1;
    else if (value === "]") brackets -= 1;
    else if (value === "{") braces += 1;
    else if (value === "}") braces -= 1;
    else if (value === "," && parens === 0 && brackets === 0 && braces === 0) {
      result.push(tokens.slice(start, offset));
      start = offset + 1;
    }
  }
  result.push(tokens.slice(start, close));
  return result;
}

function topLevelFunctionDefinitions(tokens) {
  const depths = braceDepths(tokens);
  const definitions = new Map();
  for (let offset = 0; offset < tokens.length; offset += 1) {
    if (depths[offset] !== 0 || tokens[offset].value !== "function" || tokens[offset + 1]?.type !== "identifier") continue;
    const name = tokens[offset + 1].value;
    const paramsStart = offset + 2;
    const paramsEnd = matchingDelimiter(tokens, paramsStart, "(", ")");
    const bodyStart = paramsEnd + 1;
    const bodyEnd = matchingDelimiter(tokens, bodyStart, "{", "}");
    if (paramsEnd === -1 || bodyEnd === -1) continue;
    const params = argumentSlices(tokens, paramsStart, paramsEnd).map((part) => part.length === 1 && part[0].type === "identifier" ? part[0].value : null);
    definitions.set(name, { name, params, body: tokens.slice(bodyStart + 1, bodyEnd) });
    offset = bodyEnd;
  }
  return definitions;
}

function immediatelyInvokedFunctionBlocks(tokens) {
  const depths = braceDepths(tokens);
  const unaryIifePrefixes = new Set(["!", "+", "-", "~", "void"]);
  const result = new Set();
  for (let offset = 0; offset < tokens.length; offset += 1) {
    if (depths[offset] !== 0 || tokens[offset].value !== "function" || tokens[offset + 1]?.value !== "(") continue;
    const paramsEnd = matchingDelimiter(tokens, offset + 1, "(", ")");
    const bodyStart = paramsEnd + 1;
    const bodyEnd = matchingDelimiter(tokens, bodyStart, "{", "}");
    if (paramsEnd === -1 || bodyEnd === -1) continue;
    const invokedBeforeClosingOuter = tokenValuesAt(tokens, bodyEnd + 1, ["(", ")", ")"]);
    const invokedAfterClosingOuter = tokenValuesAt(tokens, bodyEnd + 1, [")", "(", ")"]);
    // terser's negate_iife drops the wrapping parens and prefixes a unary operator instead: !function(){}()
    const invokedWithUnaryPrefix = unaryIifePrefixes.has(tokens[offset - 1]?.value)
      && tokenValuesAt(tokens, bodyEnd + 1, ["(", ")"]);
    if (invokedBeforeClosingOuter || invokedAfterClosingOuter || invokedWithUnaryPrefix) result.add(bodyStart);
    offset = bodyEnd;
  }
  return result;
}

// shared by every check that must treat a recognized top-level IIFE's body as if it were top-level script
function iifeAwareTopLevelOffsets(tokens) {
  const paths = bracePaths(tokens);
  const invokedBlocks = immediatelyInvokedFunctionBlocks(tokens);
  const result = new Set();
  for (let offset = 0; offset < tokens.length; offset += 1) {
    const path = paths[offset];
    if (path.length === 0 || (path.length === 1 && invokedBlocks.has(path[0]))) result.add(offset);
  }
  return result;
}

function liveIifeAwareTopLevelSequenceOffset(tokens, expected, start = 0) {
  const topLevel = iifeAwareTopLevelOffsets(tokens);
  const dead = deadTokenOffsets(tokens);
  for (let offset = start; offset < tokens.length; offset += 1) {
    if (topLevel.has(offset) && !dead.has(offset) && tokenValuesAt(tokens, offset, expected)) return offset;
  }
  return -1;
}

function falseBlockStarts(tokens) {
  const result = new Set();
  for (let offset = 0; offset < tokens.length; offset += 1) {
    if (tokenValuesAt(tokens, offset, ["if", "(", "false", ")", "{"])) result.add(offset + 4);
  }
  return result;
}

function bracePaths(tokens) {
  const paths = [];
  const stack = [];
  for (let offset = 0; offset < tokens.length; offset += 1) {
    paths.push([...stack]);
    if (tokens[offset].value === "{") stack.push(offset);
    else if (tokens[offset].value === "}") stack.pop();
  }
  return paths;
}

function statementEnd(tokens, start) {
  let parens = 0;
  let brackets = 0;
  let braces = 0;
  for (let offset = start; offset < tokens.length; offset += 1) {
    const value = tokens[offset].value;
    if (value === "(") parens += 1;
    else if (value === ")") parens -= 1;
    else if (value === "[") brackets += 1;
    else if (value === "]") brackets -= 1;
    else if (value === "{") braces += 1;
    else if (value === "}") braces -= 1;
    else if (value === ";" && parens === 0 && brackets === 0 && braces === 0) return offset;
  }
  return tokens.length - 1;
}

function deadTokenOffsets(tokens) {
  const result = new Set();
  const paths = bracePaths(tokens);
  const deadBlocks = falseBlockStarts(tokens);
  for (let offset = 0; offset < tokens.length; offset += 1) {
    if (paths[offset].some((block) => deadBlocks.has(block))) result.add(offset);
    if (!tokenValuesAt(tokens, offset, ["if", "(", "false", ")"]) || tokens[offset + 4]?.value === "{") continue;
    const end = statementEnd(tokens, offset + 4);
    for (let dead = offset + 4; dead <= end; dead += 1) result.add(dead);
  }
  return result;
}

function callsIn(tokens) {
  const paths = bracePaths(tokens);
  const dead = deadTokenOffsets(tokens);
  const calls = [];
  for (let offset = 0; offset < tokens.length - 1; offset += 1) {
    if (tokens[offset].type !== "identifier" || tokens[offset + 1].value !== "(" || tokens[offset - 1]?.value === "function") continue;
    const close = matchingDelimiter(tokens, offset + 1, "(", ")");
    if (close === -1) continue;
    calls.push({
      name: tokens[offset].value,
      start: offset,
      args: argumentSlices(tokens, offset + 1, close),
      path: paths[offset],
      dead: dead.has(offset),
    });
  }
  return calls;
}

function dynamicallyLoadsGameStatements(tokens, sequenceOffset) {
  for (const declaration of ["const", "let", "var"]) {
    for (let create = sequenceOffset(tokens, [declaration]); create !== -1; create = sequenceOffset(tokens, [declaration], create + 1)) {
      const gameScript = tokens[create + 1];
      if (gameScript?.type !== "identifier" || !tokenValuesAt(tokens, create, [
        declaration, gameScript.value, "=", "document", ".", "createElement", "(", "script", ")", ";",
      ])) continue;
      const source = sequenceOffset(tokens, [gameScript.value, ".", "src", "=", "game.js", ";"], create + 10);
      if (source === -1) continue;
      const append = ["document", ".", "body", ".", "appendChild", "(", gameScript.value, ")"];
      const appendOffset = sequenceOffset(tokens, append, source + 6);
      if (appendOffset === -1) continue;
      // a minifier drops the trailing ";" when the call is the script block's final statement (ASI)
      const after = tokens[appendOffset + append.length]?.value;
      if (after === undefined || after === ";") return true;
    }
  }
  return false;
}

function capabilityGatedGameLoader(tokens) {
  const depths = braceDepths(tokens);
  for (let offset = 0; offset < tokens.length; offset += 1) {
    if (depths[offset] !== 0 || !tokenValuesAt(tokens, offset, ["if", "(", "window", "."])) continue;
    const before = tokens[offset - 1]?.value;
    if (before !== undefined && before !== ";" && before !== "}") continue;
    const capability = tokens[offset + 4];
    if (capability?.type !== "identifier" || !tokenValuesAt(tokens, offset + 5, ["(", ")", ")", "{"])) continue;
    const open = offset + 8;
    const close = matchingDelimiter(tokens, open, "{", "}");
    if (close !== -1 && dynamicallyLoadsGameStatements(tokens.slice(open + 1, close), liveTopLevelSequenceOffset)) return true;
  }
  return false;
}

function dynamicallyLoadsGame(tokens, isModule = false) {
  if (dynamicallyLoadsGameStatements(tokens, liveIifeAwareTopLevelSequenceOffset)) return true;
  const startRuntime = topLevelFunctionDefinitions(tokens).get("startRuntime");
  // Minification can fold a browser capability guard around the entire runtime injection.
  if (!startRuntime || (!dynamicallyLoadsGameStatements(startRuntime.body, liveTopLevelSequenceOffset)
      && !capabilityGatedGameLoader(startRuntime.body))) return false;
  for (let offset = liveIifeAwareTopLevelSequenceOffset(tokens, ["startRuntime", "(", ")"]);
    offset !== -1;
    offset = liveIifeAwareTopLevelSequenceOffset(tokens, ["startRuntime", "(", ")"], offset + 1)) {
    const before = tokens[offset - 1]?.value;
    const after = tokens[offset + 3]?.value;
    if ((before === undefined || before === ";" || before === "}") && (after === undefined || after === ";")) return true;
  }
  if (!isModule) return false;
  const bootstrap = ["import", "(", "./platform-sdk.js", ")", ".", "then", "(", "startRuntime", ",", "failLocalBootstrap", ")"];
  for (let offset = liveIifeAwareTopLevelSequenceOffset(tokens, bootstrap);
    offset !== -1;
    offset = liveIifeAwareTopLevelSequenceOffset(tokens, bootstrap, offset + 1)) {
    const before = tokens[offset - 1]?.value;
    const after = tokens[offset + bootstrap.length]?.value;
    if ((before === undefined || before === ";" || before === "}") && (after === undefined || after === ";")) return true;
  }
  return false;
}

function helperInstantiatesPath(definition, pathParam, definitions, visited = new Set()) {
  const visitKey = `${definition.name}:${pathParam}`;
  if (visited.has(visitKey)) return false;
  visited.add(visitKey);
  const tokens = definition.body;
  const paths = bracePaths(tokens);
  const dead = deadTokenOffsets(tokens);
  for (let offset = 0; offset < tokens.length; offset += 1) {
    if (tokens[offset].type !== "identifier" || tokens[offset + 1]?.value !== "=") continue;
    const boundName = tokens[offset].value;
    let call = offset + 2;
    if (tokens[call]?.value === "await") call += 1;
    const source = tokens[call]?.value;
    if (!["fetch", "getWasmBinary"].includes(source) || tokens[call + 1]?.value !== "(" || tokens[call + 2]?.value !== pathParam) continue;
    const method = source === "fetch" ? "instantiateStreaming" : "instantiate";
    const bindingPath = paths[offset];
    if (dead.has(offset)) continue;
    for (let instantiate = call + 3; instantiate < tokens.length; instantiate += 1) {
      if (paths[instantiate].length !== bindingPath.length
          || paths[instantiate].some((block, index) => block !== bindingPath[index])) continue;
      if (dead.has(instantiate)) continue;
      if (!tokenValuesAt(tokens, instantiate, ["WebAssembly", ".", method, "(", boundName])) continue;
      const previous = tokens[instantiate - 1]?.value;
      const equals = previous === "await" ? instantiate - 2 : instantiate - 1;
      const returned = previous === "return";
      const assigned = tokens[equals]?.value === "="
        && tokens[equals - 1]?.type === "identifier"
        && ["const", "let", "var"].includes(tokens[equals - 2]?.value);
      if (returned || assigned) return true;
    }
  }
  for (const call of callsIn(tokens)) {
    if (call.dead) continue;
    const argument = pathArgument(call, pathParam);
    const child = definitions.get(call.name);
    if (argument !== -1 && child?.params[argument]
        && helperInstantiatesPath(child, child.params[argument], definitions, visited)) return true;
  }
  return false;
}

function pathArgument(call, name) {
  return call.args.findIndex((part) => part.length === 1 && part[0].type === "identifier" && part[0].value === name);
}

function instantiatesGame(body, definitions) {
  const init = liveTopLevelSequenceOffset(body, ["wasmBinaryFile"]);
  if (init === -1 || body[init].type !== "identifier") return false;
  const assignment = tokenValuesAt(body, init + 1, ["?", "?"]) ? init + 3 : init + 1;
  if (!tokenValuesAt(body, assignment, ["=", "findWasmBinary", "(", ")", ";"])) return false;
  // A second statement could replace the path or skip the instantiation.
  const next = assignment + 5;
  let start = next;
  if (body[next]?.value === "return") start += 1;
  else if (["var", "let", "const"].includes(body[next]?.value)
      && body[next + 1]?.type === "identifier" && body[next + 2]?.value === "=") start += 3;
  if (body[start]?.value === "await") start += 1;
  return callsIn(body).some((call) => {
    if (call.start !== start || call.path.length !== 0 || call.dead) return false;
    const argument = pathArgument(call, "wasmBinaryFile");
    const helper = definitions.get(call.name);
    return argument !== -1 && helper?.params[argument]
      && helperInstantiatesPath(helper, helper.params[argument], definitions);
  });
}

function inlineGameLoader(tokens, definitions) {
  // Emscripten 7 inlines createWasm into a top-level async IIFE.
  const dead = deadTokenOffsets(tokens);
  for (const open of immediatelyInvokedFunctionBlocks(tokens)) {
    if (!tokenValuesAt(tokens, open - 5, ["(", "async", "function", "(", ")"]) || dead.has(open - 5)) continue;
    const previous = tokens[open - 6]?.value;
    if (previous !== undefined && previous !== ";" && previous !== "}") continue;
    const close = matchingDelimiter(tokens, open, "{", "}");
    if (tokenValuesAt(tokens, close + 1, [")", "(", ")"])
        && instantiatesGame(tokens.slice(open + 1, close), definitions)) return true;
  }
  return false;
}

function validateGameLoader(input, label = "game.js") {
  const tokens = lexBootstrapScript(Buffer.isBuffer(input) ? input.toString("utf8") : String(input));
  const definitions = topLevelFunctionDefinitions(tokens);
  const finder = definitions.get("findWasmBinary");
  const creator = definitions.get("createWasm");
  const finderReturnsGame = finder
    && liveTopLevelSequenceOffset(finder.body, ["return", "locateFile", "(", "game.wasm", ")"]) !== -1;
  const namedInvocation = creator && callsIn(tokens).some((call) => {
    if (call.name !== "createWasm" || call.args.length !== 0 || call.path.length !== 0 || call.dead) return false;
    const previous = tokens[call.start - 1]?.value;
    return previous === undefined || previous === ";" || previous === "}";
  });
  const namedLoader = namedInvocation && instantiatesGame(creator.body, definitions);
  if (!finderReturnsGame || (!namedLoader && !inlineGameLoader(tokens, definitions))) {
    throw new Error(`${label} is not a linked executable Emscripten game.wasm loader`);
  }
}

/* What a portal-specific build may add after the four pinned members. Each one
   is optional and each stays a literal the release cannot compute, so a build
   can neither point saves at another host nor report to another project. The
   order is fixed: an unexpected member ends the sequence and fails the parse. */
const OPTIONAL_CONFIG_MEMBERS = Object.freeze([
  ["saveEndpoint", (token) => token?.type === "string" && token.value.startsWith("https://")],
  ["gamePushProjectId", (token) => token?.type === "string" && /^[0-9]+$/.test(token.value)],
  ["gamePushPublicToken", (token) => token?.type === "string" && /^[A-Za-z0-9_-]{8,}$/.test(token.value)],
]);

function parseReleaseConfig(html, requireRuntimeBuild = true) {
  const marker = "window.__PLATFORM_SDK_CONFIG__";
  const withoutComments = html.replace(/<!--[\s\S]*?-->/g, "");
  const configs = [];
  let loadsGame = false;
  for (const [scriptIndex, match] of [...withoutComments.matchAll(/<script\b([^>]*)>([\s\S]*?)<\/script\s*>/gi)].entries()) {
    const attributes = scriptAttributes(match[1]);
    if (!executableScript(attributes)) continue;
    const src = attributes.get("src");
    if (src !== undefined) {
      if (src === "game.js") loadsGame = true;
      continue;
    }
    const tokens = lexBootstrapScript(match[2]);
    if (dynamicallyLoadsGame(tokens, attributes.get("type") === "module")) loadsGame = true;
    const dead = deadTokenOffsets(tokens);
    const topLevelOffsets = iifeAwareTopLevelOffsets(tokens);
    for (let offset = 0; offset < tokens.length; offset += 1) {
      if (dead.has(offset) || !topLevelOffsets.has(offset)) continue;
      const prefix = ["window", ".", "__PLATFORM_SDK_CONFIG__", "=", "Object", ".", "freeze", "(", "{", "target", ":"];
      if (!tokenValuesAt(tokens, offset, prefix)) continue;
      const target = tokens[offset + prefix.length];
      const middle = [",", "platformSdk", ":"];
      const middleOffset = offset + prefix.length + 1;
      const adapter = tokens[middleOffset + middle.length];
      const suffixOffset = middleOffset + middle.length + 1;
      const suffix = [",", "release", ":"];
      const release = tokens[suffixOffset + suffix.length];
      const fingerprintOffset = suffixOffset + suffix.length + 1;
      if (!requireRuntimeBuild && tokenValuesAt(tokens, fingerprintOffset, ["}", ")", ";"])) {
        if (target?.type !== "string" || !tokenValuesAt(tokens, middleOffset, middle)
            || adapter?.type !== "string" || !tokenValuesAt(tokens, suffixOffset, suffix)
            || !["true", "false"].includes(release?.value)) {
          throw new Error(`release HTML has an invalid executable ${marker} assignment`);
        }
        configs.push({ target: target.value, platformAdapter: adapter.value, release: release.value === "true", scriptIndex });
        continue;
      }
      const fingerprintPrefix = [",", "runtimeBuildFingerprint", ":"];
      const fingerprint = tokens[fingerprintOffset + fingerprintPrefix.length];
      const endOffset = fingerprintOffset + fingerprintPrefix.length + 1;
      /* A portal that stores nothing needs the game's own save backend named
         here; it is the one optional member, and it is still pinned to a
         literal https URL so a release cannot point saves anywhere else. */
      let closeOffset = endOffset;
      const optional = {};
      let optionalValid = true;
      for (const [name, valid] of OPTIONAL_CONFIG_MEMBERS) {
        const prefix = [",", name, ":"];
        if (!tokenValuesAt(tokens, closeOffset, prefix)) continue;
        const value = tokens[closeOffset + prefix.length];
        if (!valid(value)) optionalValid = false;
        optional[name] = value?.value;
        closeOffset += prefix.length + 1;
      }
      if (target?.type !== "string" || !tokenValuesAt(tokens, middleOffset, middle)
          || adapter?.type !== "string" || !tokenValuesAt(tokens, suffixOffset, suffix)
          || !["true", "false"].includes(release?.value)
          || !tokenValuesAt(tokens, fingerprintOffset, fingerprintPrefix)
          || fingerprint?.type !== "string" || !SHA256.test(fingerprint.value)
          || !optionalValid
          || !tokenValuesAt(tokens, closeOffset, ["}", ")", ";"])) {
        throw new Error(`release HTML has an invalid executable ${marker} assignment`);
      }
      configs.push({
        target: target.value,
        platformAdapter: adapter.value,
        release: release.value === "true",
        runtimeBuildFingerprint: fingerprint.value,
        ...optional,
        scriptIndex,
      });
    }
  }
  if (configs.length !== 1) throw new Error(`release HTML must contain exactly one executable inline ${marker} assignment`);
  if (!loadsGame) throw new Error("release entrypoint index.html does not executably load game.js");
  return configs[0];
}

function executableInlineScripts(html) {
  const scripts = [];
  const withoutComments = String(html).replace(/<!--[\s\S]*?-->/g, "");
  for (const [index, match] of [...withoutComments.matchAll(/<script\b([^>]*)>([\s\S]*?)<\/script\s*>/gi)].entries()) {
    const attributes = scriptAttributes(match[1]);
    if (!executableScript(attributes)) continue;
    scripts.push({ index, attributes, body: match[2] });
  }
  return scripts;
}

function diagnosticReporterTags(html) {
  return [...String(html).replace(/<!--[\s\S]*?-->/g, "").matchAll(/<script\b([^>]*)>([\s\S]*?)<\/script\s*>/gi)]
    .map((match) => ({ attributes: scriptAttributes(match[1]), body: match[2] }))
    .filter((script) => script.attributes.get("id") === "platform-diagnostics");
}

function classicDiagnosticsReporter(attributes) {
  if (attributes.has("src") || attributes.has("nomodule")) return false;
  if (!attributes.has("type")) return true;
  const type = String(attributes.get("type") || "").trim().toLowerCase().split(";", 1)[0].trim();
  return type === "" || [
    "text/javascript",
    "application/javascript",
    "text/ecmascript",
    "application/ecmascript",
  ].includes(type);
}

function diagnosticReporterArguments(storageNamespace, crashStoragePrefix, runtimeScript) {
  const storagePrefix = crashStoragePrefix ?? `${storageNamespace}.crash`;
  if (typeof storagePrefix !== "string" || !/^[A-Za-z0-9][A-Za-z0-9_.-]*$/.test(storagePrefix)) {
    throw new Error("platform diagnostics crashStoragePrefix must be a safe storage key prefix");
  }
  if (typeof runtimeScript !== "string" || !/^[A-Za-z0-9][A-Za-z0-9_.-]*\.js$/.test(runtimeScript)) {
    throw new Error("platform diagnostics runtimeScript must be a safe JavaScript filename");
  }
  return { storagePrefix, runtimeScript };
}

function diagnosticReporterSource(studioRoot) {
  const sourcePath = join(studioRoot, "features", "platform-sdk", "web", "runtime-diagnostics.js");
  if (!existsSync(sourcePath)) throw new Error("platform diagnostics shared source is missing");
  const releaseDir = join(studioRoot, "features", "platform-sdk", "web", "release");
  const manifest = readJson(join(releaseDir, "manifest.json"), "platform SDK release bundle manifest");
  const record = manifest.schema === "ai_studio.platform_sdk.release_bundles.v1" ? manifest.diagnostics : null;
  if (!record || record.sourceSha256 !== sha256(readFileSync(sourcePath))) throw new Error("stale release platform diagnostics bundle source");
  const bundle = readFileSync(join(releaseDir, "runtime-diagnostics.min.js"));
  if (record.bundleSha256 !== sha256(bundle)) throw new Error("invalid release platform diagnostics bundle bytes");
  return bundle.toString("utf8").trimEnd();
}

function diagnosticReporterBody(studioRoot, storageNamespace, crashStoragePrefix, runtimeScript = "game.js") {
  const source = diagnosticReporterSource(studioRoot);
  const args = diagnosticReporterArguments(storageNamespace, crashStoragePrefix, runtimeScript);
  return `${source}\nwindow.__platformDiagnostics = installPlatformDiagnostics(window, { storagePrefix: '${args.storagePrefix}', runtimeScript: '${args.runtimeScript}' });`;
}

function canonicalDiagnosticsBody(value) {
  return String(value).trim().replace(/\r\n/g, "\n");
}

function isPlatformBootstrap(body) {
  const tokens = lexBootstrapScript(body);
  return tokens.some((token, index) => token.value === "import" && (
    tokens[index + 1]?.type === "string" && tokens[index + 1].value === "./platform-sdk.js"
    || tokenValuesAt(tokens, index, ["import", "(", "./platform-sdk.js", ")"])
  ));
}

function validatePlatformDiagnostics(html, studioRoot, storageNamespace, configScriptIndex, crashStoragePrefix, runtimeScript) {
  const expected = diagnosticReporterBody(studioRoot, storageNamespace, crashStoragePrefix, runtimeScript);
  const scripts = executableInlineScripts(html);
  const reporterTags = diagnosticReporterTags(html);
  if (reporterTags.length !== 1) throw new Error("release HTML must contain exactly one platform diagnostics reporter");
  if (!classicDiagnosticsReporter(reporterTags[0].attributes)) {
    throw new Error("release platform diagnostics reporter must be a classic inline JavaScript script");
  }
  const reporters = scripts.filter((script) => !script.attributes.has("src") && script.attributes.get("id") === "platform-diagnostics");
  if (reporters.length !== 1) throw new Error("release HTML must contain exactly one executable platform diagnostics reporter");
  const reporter = reporters[0];
  if (canonicalDiagnosticsBody(reporter.body) !== canonicalDiagnosticsBody(expected)) {
    throw new Error("release platform diagnostics reporter does not match the shared source and generated arguments");
  }
  if (scripts.filter((script) => canonicalDiagnosticsBody(script.body) === canonicalDiagnosticsBody(expected)).length !== 1) {
    throw new Error("release HTML has duplicated executable platform diagnostics reporter body");
  }
  if (reporter.index <= configScriptIndex) throw new Error("release platform diagnostics reporter must follow the frozen config");
  if (scripts.some((script) => script.index < reporter.index && isPlatformBootstrap(script.body))) {
    throw new Error("release platform diagnostics reporter must precede the platform bootstrap");
  }
  const gameScript = scripts.find((script) => script.attributes.get("src") === "game.js");
  if (gameScript && reporter.index >= gameScript.index) {
    throw new Error("release platform diagnostics reporter must precede game.js");
  }
}

function artifactPlatformSdkDependencies(gameDir, dependencies) {
  if (dependencies) return validateDependencies(dependencies);
  const dependencyPath = gameDir && join(resolve(gameDir), "dependencies.json");
  return dependencyPath && existsSync(dependencyPath)
    ? validateDependencies(readJson(dependencyPath, "dependencies"))
    : null;
}

function readUleb(bytes, offset, label) {
  let value = 0;
  let shift = 0;
  for (let count = 0; count < 5; count += 1) {
    if (offset >= bytes.length) throw new Error(`truncated WASM ${label}`);
    const byte = bytes[offset++];
    value |= (byte & 0x7f) << shift;
    if ((byte & 0x80) === 0) return { value: value >>> 0, offset };
    shift += 7;
  }
  throw new Error(`invalid WASM ${label}`);
}

export function validateWasmRelease(input) {
  const bytes = Buffer.isBuffer(input) ? input : Buffer.from(input);
  if (bytes.length < WASM_MAGIC.length || !bytes.subarray(0, WASM_MAGIC.length).equals(WASM_MAGIC)) {
    throw new Error("invalid WebAssembly magic or version");
  }
  if (!WebAssembly.validate(bytes)) throw new Error("invalid WebAssembly structure");
  let offset = WASM_MAGIC.length;
  const sections = new Set();
  while (offset < bytes.length) {
    const id = bytes[offset++];
    if (id > 13) throw new Error(`invalid WASM section id ${id}`);
    const size = readUleb(bytes, offset, "section size");
    offset = size.offset;
    const end = offset + size.value;
    if (end > bytes.length) throw new Error("truncated WASM section payload");
    if (id === 0) {
      const nameLength = readUleb(bytes, offset, "custom section name");
      const nameEnd = nameLength.offset + nameLength.value;
      if (nameEnd > end) throw new Error("truncated WASM custom section name");
      const name = bytes.subarray(nameLength.offset, nameEnd).toString("utf8");
      const lowered = name.toLowerCase();
      if (lowered === "name" || lowered.includes("debug") || lowered.includes("source") || lowered === "external_debug_info") {
        throw new Error(`debug/name/source-map WASM custom section is forbidden: ${name}`);
      }
    } else sections.add(id);
    offset = end;
  }
  const markerText = bytes.toString("latin1").toLowerCase();
  const marker = WASM_FORBIDDEN_MARKERS.find((value) => markerText.includes(value.toLowerCase()));
  if (marker) throw new Error(`DevAPI/debug marker is forbidden in release WASM: ${marker}`);
  if (!sections.has(7) || ![2, 3, 5].some((id) => sections.has(id))) {
    throw new Error("release WASM is empty or lacks a stable game module shape");
  }
  const exports = WebAssembly.Module.exports(new WebAssembly.Module(bytes));
  if (!exports.some((entry) => entry.kind === "function") || !exports.some((entry) => entry.kind === "memory")) {
    throw new Error("release WASM lacks the required function and memory exports for the game module shape");
  }
  return true;
}

export function validateRuntimeBuildWitness(input, runtimeBuild) {
  const record = validateRuntimeBuildRecord(runtimeBuild);
  const marker = Buffer.from(runtimeBuildWitness(record), "ascii");
  const bytes = Buffer.isBuffer(input) ? input : Buffer.from(input);
  if (bytes.indexOf(marker) < 0) {
    throw new Error("release WASM does not contain the compiled runtime build fingerprint witness");
  }
  return true;
}

function expectedPlatformBytes(studioRoot, adapter) {
  const web = join(studioRoot, "features", "platform-sdk", "web");
  return new Map([
    ["platform-sdk.js", readFileSync(join(web, "platform-sdk.js"))],
    ["platform-sdk-adapter.js", readFileSync(join(web, "adapters", `${adapter}.js`))],
  ]);
}

function classicPlatformModule(input, label) {
  const output = [];
  const expectedImports = label === "platform-sdk.js" ? new Set([
    'import { createPlatformSdkAdapter } from "./platform-sdk-adapter.js";',
  ]) : new Set();
  for (const line of String(input).split(/\r?\n/)) {
    if (/^\s*import\s/.test(line)) {
      if (!expectedImports.delete(line.trim())) throw new Error(`unsupported ES module import in ${label}`);
      continue;
    }
    const classic = line.replace(
      /^(\s*)export\s+((?:async\s+)?function|const|let|var|class)\b/,
      "$1$2",
    );
    if (/^\s*(?:import|export)\b/.test(classic)) {
      throw new Error(`unsupported ES module syntax in ${label}`);
    }
    output.push(classic);
  }
  if (expectedImports.size !== 0) throw new Error(`required ES module import is missing from ${label}`);
  return output.join("\n").trimEnd();
}

function platformBundlePrefix(studioRoot, adapter) {
  const sources = expectedPlatformBytes(studioRoot, adapter);
  const ordered = [
    ["platform-sdk-adapter.js", sources.get("platform-sdk-adapter.js")],
    ["platform-sdk.js", sources.get("platform-sdk.js")],
  ];
  const body = ordered.map(([path, bytes]) => classicPlatformModule(bytes.toString("utf8"), path)).join("\n\n");
  const source = Buffer.from(`(function () {\n${body}\n}());\n`, "utf8");
  const releaseDir = join(studioRoot, "features", "platform-sdk", "web", "release");
  const manifest = readJson(join(releaseDir, "manifest.json"), "platform SDK release bundle manifest");
  const record = manifest.schema === "ai_studio.platform_sdk.release_bundles.v1"
    ? manifest.adapters && manifest.adapters[adapter]
    : null;
  if (!record || record.sourceSha256 !== sha256(source)) throw new Error(`stale release SDK bundle source: ${adapter}`);
  const bundle = readFileSync(join(releaseDir, `${adapter}.min.js`));
  if (record.bundleSha256 !== sha256(bundle)) throw new Error(`invalid release SDK bundle bytes: ${adapter}`);
  return bundle;
}

export function bundlePlatformIntoGame(loader, studioRoot, adapter) {
  return Buffer.concat([wrapPlatformSdkBundleForRelease(platformBundlePrefix(studioRoot, adapter)), Buffer.from(loader)]);
}

export function wrapPlatformSdkBundleForRelease(bundle) {
  return Buffer.concat([
    Buffer.from("try {\n", "utf8"),
    bundle,
    Buffer.from("\n} catch (error) {\n  try { window.__platformDiagnostics.report('boot.sdk_failed', error); } catch (_) {}\n  try { window.__showRuntimeFatal(); } catch (_) {}\n  throw error;\n}\n", "utf8"),
  ]);
}

function hasExecutablePlatformModuleReference(html) {
  const withoutComments = String(html).replace(/<!--[\s\S]*?-->/g, "");
  for (const match of withoutComments.matchAll(/<script\b([^>]*)>([\s\S]*?)<\/script\s*>/gi)) {
    const attributes = scriptAttributes(match[1]);
    if (!executableScript(attributes)) continue;
    if (["platform-sdk.js", "platform-sdk-adapter.js", "platform-sdk-core.js", "./platform-sdk.js", "./platform-sdk-adapter.js", "./platform-sdk-core.js"].includes(attributes.get("src"))) return true;
    if (isPlatformBootstrap(match[2])) return true;
  }
  return false;
}

function releaseAssetNotices(gameDir) {
  if (!usesPackInputReceipt(gameDir)) return "";
  const provenance = readJson(join(gameDir, "assets", "release-provenance.json"), "release provenance");
  if (provenance?.schema !== "ai_studio.game_release_provenance.v1" || !Array.isArray(provenance.records)) {
    throw new Error("game release provenance is invalid");
  }
  const notices = provenance.records.filter((row) => row.license === "CC-BY-3.0")
    .map((row) => [row.credit_text, row.license_url, `Changes to ${row.asset}`, row.transform].join("\n"))
    .sort().join("\n\n");
  if (!notices) return "";
  const escaped = notices.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;");
  return `<template id="asset-notices"><pre>${escaped}</pre></template>`;
}

function bundledReleaseHtml(input, useDiagnosticsBootstrap = false, assetNotices = "") {
  let replacements = 0;
  const html = String(input).replace(/<script\b([^>]*)>([\s\S]*?)<\/script\s*>/gi, (whole, rawAttributes, body) => {
    const attributes = scriptAttributes(rawAttributes);
    const type = String(attributes.get("type") || "").trim().toLowerCase();
    if (useDiagnosticsBootstrap && type === "module" && !attributes.has("src")) {
      const bootstrap = /\bimport\s*\(\s*["']\.\/platform-sdk\.js["']\s*\)\s*\.then\s*\(\s*startRuntime\s*,\s*failLocalBootstrap\s*\)\s*;?/g;
      const count = [...body.matchAll(bootstrap)].length;
      if (count === 0) return whole;
      replacements += count;
      const classicAttributes = rawAttributes.replace(/\s+type\s*=\s*(?:"module"|'module'|module)/i, "");
      return `<script${classicAttributes}>${body.replace(bootstrap, "startRuntime();")}</script>`;
    }
    if (type !== "module" || !/^\s*import\s*["']\.\/platform-sdk\.js["'];?/m.test(body)) return whole;
    // a minifier can put later statements on the same source line right after the import, so the
    // removed match must not require the line to end at the import's trailing ";"
    const bundledBody = body.replace(/^\s*import\s*["']\.\/platform-sdk\.js["'];?/gm, () => {
      replacements += 1;
      return "";
    });
    return whole.replace(body, bundledBody);
  });
  if (replacements > 1) throw new Error("release HTML has multiple platform SDK module bootstraps");
  if (useDiagnosticsBootstrap && replacements !== 1) {
    throw new Error("release HTML must contain one caught platform SDK bootstrap");
  }
  if (replacements === 0) parseReleaseConfig(String(input));
  if (hasExecutablePlatformModuleReference(html)) {
    throw new Error("release HTML contains an unsupported platform SDK bootstrap");
  }
  const end = html.search(/(?:<\/body\s*>\s*)?(?:<\/html\s*>\s*)?$/i);
  return Buffer.from(html.slice(0, end) + assetNotices + html.slice(end), "utf8");
}

function packagedWebFiles(files, target, studioRoot, adapter, useDiagnosticsBootstrap = false, assetNotices = "") {
  return files
    .filter(({ path }) => !PLATFORM_MODULE_PATHS.includes(path))
    .map(({ path, bytes }) => {
      if (path === "game.js") return { path, bytes: bundlePlatformIntoGame(bytes, studioRoot, adapter) };
      if (path === "index.html") return { path, bytes: bundledReleaseHtml(bytes.toString("utf8"), useDiagnosticsBootstrap, assetNotices) };
      // itch.io compresses only the extensions it knows. A file that is gzip already it serves with the matching header.
      if (target === "itch" && path.endsWith(".ntpack")) return { path, bytes: gzipSync(bytes, { level: 9 }) };
      return { path, bytes };
    });
}

function validateBundledPlatform(input, studioRoot, adapter, label) {
  const expected = wrapPlatformSdkBundleForRelease(platformBundlePrefix(studioRoot, adapter));
  const actual = Buffer.isBuffer(input) ? input : Buffer.from(input || "");
  if (actual.subarray(0, expected.length).equals(expected)) return;
  throw new Error(`${label} does not embed the selected platform SDK source`);
}

function fileBytes(artifactDir, paths) {
  return paths.map((path) => ({ path, bytes: readFileSync(join(artifactDir, ...path.split("/"))) }));
}

export function validateWebArtifact({ artifactDir, target, studioRoot = DEFAULT_STUDIO_ROOT, gameDir, dependencies, identity, crashStoragePrefix, runtimeScript }) {
  const root = resolve(artifactDir);
  if (!existsSync(root) || !statSync(root).isDirectory()) throw new Error(`web artifact directory is missing: ${root}`);
  const assetPacks = readGameAssetPacks(gameDir);
  const contract = withGameAssetPacks(targetManifest(resolve(studioRoot), target), assetPacks);
  const actual = collectFiles(root);
  exactAllowlist(actual, contract.required_files, contract.optional_files);
  validateGameAssetPackFiles(root, assetPacks);

  const html = readFileSync(join(root, "index.html"), "utf8");
  const config = parseReleaseConfig(html);
  const platformDependencies = artifactPlatformSdkDependencies(gameDir, dependencies);
  if (requiresPlatformDiagnostics(platformDependencies)) {
    const gameIdentity = identity || (gameDir && readJson(join(resolve(gameDir), "game.json"), "game identity"));
    if (!gameIdentity) throw new Error("platform diagnostics validation requires the game identity");
    validatePlatformDiagnostics(html, resolve(studioRoot), validateIdentity(gameIdentity).storageNamespace, config.scriptIndex, crashStoragePrefix, runtimeScript);
  }
  const runtimeRecord = readJson(join(root, "runtime-build.json"), "runtime build record");
  if (runtimeRecord.schema === "ai_studio.runtime_build.preview.v1") throw new Error("preview web artifacts cannot be packaged or released");
  const runtimeBuild = validateRuntimeBuildRecord(runtimeRecord);
  if (JSON.stringify(assetPacks) !== JSON.stringify(runtimeBuild.assetPacks?.packs || [])) {
    throw new Error("game asset pack declaration does not match the runtime build fingerprint");
  }
  if (config.target !== target) throw new Error(`release target mismatch: expected ${target}, found ${config.target || "missing"}`);
  if (config.platformAdapter !== contract.platform_sdk) {
    throw new Error(`release adapter mismatch: expected ${contract.platform_sdk}, found ${config.platformAdapter || "missing"}`);
  }
  if (!config.release) throw new Error("release metadata is missing release=true");
  if (config.runtimeBuildFingerprint !== runtimeBuild.fingerprint) {
    throw new Error("release HTML runtime build fingerprint does not match runtime-build.json");
  }
  if (runtimeBuild.schema !== "ai_studio.runtime_build.v2"
      || !isSelectedReleaseProfile(runtimeBuild.profile, target, contract.platform_sdk)) {
    throw new Error("runtime build profile does not match the selected release target");
  }
  if (readFileSync(join(root, "game.wasm")).length === 0 || readFileSync(join(root, "assets", "game.ntpack")).length === 0) {
    throw new Error("required game payload is empty");
  }
  const wasmBytes = readFileSync(join(root, "game.wasm"));
  validateWasmRelease(wasmBytes);
  validateRuntimeBuildWitness(wasmBytes, runtimeBuild);
  validateGameLoader(readFileSync(join(root, "game.js")));
  for (const [path, expected] of expectedPlatformBytes(studioRoot, contract.platform_sdk)) {
    if (!readFileSync(join(root, path)).equals(expected)) {
      throw new Error(path === "platform-sdk-adapter.js" ? `platform adapter mismatch for ${target}` : `platform source mismatch for ${path}`);
    }
  }
  const inspection = inspectPlatformSdkArtifact({ target, artifactDir: root, production: true, requireFiles: true });
  if (!inspection.ok) throw new Error(`platform artifact inspection failed: ${inspection.violations.map((item) => `${item.reason}:${basename(item.file)}`).join(", ")}`);

  for (const path of actual.filter((entry) => /\.(?:html|js|json)$/i.test(entry))) {
    const text = readFileSync(join(root, ...path.split("/")), "utf8");
    const marker = RELEASE_FORBIDDEN_TEXT_MARKERS.find((value) => text.includes(value));
    if (marker) throw new Error(`development-only payload is forbidden in final artifact: ${path} (${marker})`);
  }
  if (target === "playgama") {
    const configPath = join(root, "playgama-bridge-config.json");
    const bridge = readJson(configPath, "Playgama Bridge config");
    if (bridge.replace_before_submission === true || String(bridge.schema || "").includes("placeholder")) {
      throw new Error("Playgama placeholder configuration must be replaced before packaging");
    }
  }
  const presentOptional = contract.optional_files.filter(
    (path) => existsSync(join(root, ...path.split("/"))));
  return { artifactDir: root, contract, runtimeBuild, assetPacks, files: fileBytes(root, [...contract.required_files, ...presentOptional]) };
}

function withGameAssetPacks(contract, packs) {
  return {
    ...contract,
    required_files: [...new Set([...contract.required_files, ...packs])],
    packaged_required_files: [...new Set([...contract.packaged_required_files, ...packs])],
    optional_files: contract.optional_files.filter((path) => !packs.includes(path)),
  };
}

function validateReopenedPayload(entries, target, studioRoot, requireRuntimeBuild = true, dependencies, identity, crashStoragePrefix, runtimeScript, assetPacks = []) {
  const contract = withGameAssetPacks(targetManifest(studioRoot, target), assetPacks);
  const actual = [...entries.keys()];
  const required = requireRuntimeBuild
    ? contract.packaged_required_files
    : contract.required_files.filter((path) => path !== "runtime-build.json");
  const optionalSet = new Set(contract.optional_files);
  const expected = [...required, "release.json"].sort();
  const actualLessOptional = actual.filter((path) => !optionalSet.has(path)).sort();
  if (JSON.stringify(actualLessOptional) !== JSON.stringify(expected)) throw new Error("reopened ZIP exact allowlist mismatch");
  for (const path of actual) {
    if ((optionalSet.has(path) || assetPacks.includes(path)) && !entries.get(path)?.length) throw new Error(`reopened ZIP pack/optional payload is empty: ${path}`);
  }
  const html = entries.get("index.html")?.toString("utf8") || "";
  const config = parseReleaseConfig(html, requireRuntimeBuild);
  if (requiresPlatformDiagnostics(dependencies)) {
    if (!identity?.storageNamespace) throw new Error("reopened ZIP platform diagnostics validation requires the game identity");
    validatePlatformDiagnostics(html, studioRoot, identity.storageNamespace, config.scriptIndex, crashStoragePrefix, runtimeScript);
  }
  const runtimeBuild = requireRuntimeBuild
    ? validateRuntimeBuildRecord(JSON.parse(entries.get("runtime-build.json")?.toString("utf8") || "null")) : null;
  if (config.target !== target || config.platformAdapter !== contract.platform_sdk || !config.release
      || (requireRuntimeBuild && config.runtimeBuildFingerprint !== runtimeBuild.fingerprint)) {
    throw new Error("reopened ZIP target/adapter/release mismatch");
  }
  if (requireRuntimeBuild && (runtimeBuild.schema !== "ai_studio.runtime_build.v2"
      || !isSelectedReleaseProfile(runtimeBuild.profile, target, contract.platform_sdk))) {
    throw new Error("reopened ZIP runtime build profile mismatch");
  }
  if (!entries.get("game.wasm")?.length || !entries.get("assets/game.ntpack")?.length) throw new Error("reopened ZIP required payload is empty");
  validateWasmRelease(entries.get("game.wasm"));
  if (requireRuntimeBuild) validateRuntimeBuildWitness(entries.get("game.wasm"), runtimeBuild);
  validateGameLoader(entries.get("game.js"), "reopened ZIP game.js");
  if (requireRuntimeBuild) {
    validateBundledPlatform(entries.get("game.js"), studioRoot, contract.platform_sdk, "reopened ZIP game.js");
  } else {
    for (const [path, expected] of expectedPlatformBytes(studioRoot, contract.platform_sdk)) {
      if (!entries.get(path)?.equals(expected)) {
        throw new Error(path === "platform-sdk-adapter.js"
          ? "reopened ZIP platform adapter mismatch" : `reopened ZIP platform source mismatch for ${path}`);
      }
    }
  }
  const forbidden = [...new Set([...(contract.sdk_policy?.forbidden_markers || []), ...RELEASE_FORBIDDEN_TEXT_MARKERS])];
  for (const [path, bytes] of entries) {
    if (!/\.(?:html|js|json)$/i.test(path)) continue;
    const text = bytes.toString("utf8");
    const marker = forbidden.find((value) => text.includes(value));
    if (marker) throw new Error(`reopened ZIP forbidden marker in ${path}: ${marker}`);
  }
  /* A portal that forbids self-hosting its SDK is served by exactly one string
     in the bundle, and a minifier that rewrote or dropped it would be found by
     the portal's reviewer instead of here. */
  for (const marker of contract.sdk_policy?.required_markers || []) {
    const present = [...entries].some(([path, bytes]) =>
      /\.(?:html|js)$/i.test(path) && bytes.toString("utf8").includes(marker));
    if (!present) throw new Error(`reopened ZIP is missing a required ${target} marker: ${marker}`);
  }
  if (target === "playgama") {
    const bridge = JSON.parse(entries.get("playgama-bridge-config.json")?.toString("utf8") || "null");
    if (!bridge || bridge.replace_before_submission === true || String(bridge.schema || "").includes("placeholder")) {
      throw new Error("reopened ZIP contains Playgama placeholder configuration");
    }
  }
  return contract;
}

export function packageWebArtifact(options) {
  const gameDir = resolve(options.gameDir);
  const target = options.target || "itch";
  const studioRoot = resolve(options.studioRoot || findStudioRoot(gameDir));
  const identity = validateIdentity(options.identity || readJson(join(gameDir, "game.json"), "game identity"));
  const dependencyPath = join(gameDir, "dependencies.json");
  const dependencies = validateDependencies(options.dependencies || readJson(dependencyPath, "dependencies"));
  requirePlatformSdkDependency(dependencies);
  (options.dependencyVerifier || verifyDependencySources)({ studioRoot, dependencies, ...(options.git ? { git: options.git } : {}) });
  const validated = validateWebArtifact({
    artifactDir: options.artifactDir,
    target,
    studioRoot,
    gameDir,
    dependencies,
    identity,
    crashStoragePrefix: options.crashStoragePrefix,
    runtimeScript: options.runtimeScript,
  });
  const expectedRuntimeBuild = (options.runtimeBuildVerifier || createRuntimeBuildRecord)({
    gameDir, studioRoot, dependencies,
    compileProfile: options.compileProfile || compileProfileForTarget(target, "wasm-release"),
  });
  if (JSON.stringify(validated.runtimeBuild) !== JSON.stringify(expectedRuntimeBuild)) {
    throw new Error("artifact runtime build fingerprint does not match current game/dependency inputs");
  }
  const assetAuditProof = options.assetAuditProof;
  const assetPack = validated.files.find(({ path }) => path === "assets/game.ntpack")?.bytes;
  if (assetAuditProof?.schema !== "ai_studio.game_release_asset_audit.v1"
      || assetAuditProof.ok !== true
      || assetAuditProof.runtimeFingerprint !== expectedRuntimeBuild.fingerprint
      || !/^[0-9a-f]{64}$/.test(assetAuditProof.assetPackSha256 || "")
      || !assetPack
      || assetAuditProof.assetPackSha256 !== sha256(assetPack)) {
    throw new Error("package requires a successful asset audit for the current runtime fingerprint");
  }
  const releaseFiles = packagedWebFiles(
    validated.files,
    target,
    studioRoot,
    validated.contract.platform_sdk,
    requiresPlatformDiagnostics(dependencies),
    releaseAssetNotices(gameDir),
  );
  return publishWebRelease({
    gameDir, identity, target, adapter: validated.contract.platform_sdk,
    dependencies, runtimeBuild: validated.runtimeBuild, releaseFiles,
    siteFiles: validated.files, artifactDir: validated.artifactDir,
    outDir: options.outDir, publisher: options.publisher, proof: options.proof || "game",
    assetPacks: validated.assetPacks.length ? gameAssetPackDeclaration(validated.assetPacks) : null,
    verifyPackage: ({ zipPath, manifestPath, expectedTarget }) => verifyWebPackage({
      zipPath, manifestPath, expectedTarget, studioRoot,
      crashStoragePrefix: options.crashStoragePrefix, runtimeScript: options.runtimeScript,
    }),
  });
}

export function verifyWebPackage({ zipPath, manifestPath, expectedTarget, studioRoot = DEFAULT_STUDIO_ROOT, crashStoragePrefix, runtimeScript }) {
  const zipBytes = readFileSync(zipPath);
  const manifest = readJson(manifestPath, "artifact manifest");
  const runtimeBuildRequired = manifest.schema === "ai_studio.game.artifact_manifest.v2";
  if (!runtimeBuildRequired && manifest.schema !== "ai_studio.game.artifact_manifest.v1") {
    throw new Error("artifact manifest schema mismatch");
  }
  exactKeys(manifest, runtimeBuildRequired
    ? ["schema", "game", "target", "platformAdapter", "artifact", "entrypoint", "releaseMetadataSha256", "dependencies", "runtimeBuild", "entries"]
    : ["schema", "game", "target", "platformAdapter", "artifact", "entrypoint", "releaseMetadataSha256", "dependencies", "entries"], "artifact manifest");
  validateManifestGame(manifest.game, "artifact manifest game");
  exactKeys(manifest.artifact, ["file", "size", "sha256"], "artifact manifest ZIP");
  exactKeys(manifest.dependencies, ["sha256", "record"], "artifact manifest dependencies");
  if (!Array.isArray(manifest.entries)) throw new Error("artifact manifest entries must be an array");
  if (expectedTarget && manifest.target !== expectedTarget) throw new Error(`artifact target mismatch: expected ${expectedTarget}, found ${manifest.target}`);
  if (manifest.artifact.file !== basename(zipPath) || manifest.artifact.size !== zipBytes.length || manifest.artifact.sha256 !== sha256(zipBytes)) {
    throw new Error("artifact ZIP hash/size/name mismatch");
  }
  const { entries, compression } = readZip(zipBytes, { allowDeflate: manifest.target === "itch" });
  const canonical = createZip([...entries].map(([path, bytes]) => ({ path, bytes })), { compression });
  if (!canonical.equals(zipBytes)) throw new Error("artifact is not a byte-canonical ZIP after reopen");
  const releaseBytes = entries.get("release.json");
  if (!releaseBytes) throw new Error("release metadata is missing from ZIP");
  const release = JSON.parse(releaseBytes.toString("utf8"));
  const releaseKeys = runtimeBuildRequired
    ? ["schema", "game", "target", "platformAdapter", "entrypoint", "dependenciesSha256", "runtimeBuildFingerprint", "build", "proof"]
    : ["schema", "game", "target", "platformAdapter", "entrypoint", "dependenciesSha256", "build", "proof"];
  const assetPacks = runtimeBuildRequired && Object.hasOwn(release, "assetPacks")
    ? validateGameAssetPacks(release.assetPacks) : [];
  if (Object.hasOwn(release, "assetPacks") && runtimeBuildRequired) releaseKeys.push("assetPacks");
  exactKeys(release, releaseKeys, "ZIP release metadata");
  validateManifestGame(release.game, "ZIP release game");
  exactKeys(release.build, ["preset", "devapi", "debug"], "ZIP release build");
  if (release.schema !== `ai_studio.game.release.${runtimeBuildRequired ? "v2" : "v1"}` || release.target !== manifest.target
      || release.platformAdapter !== manifest.platformAdapter || release.entrypoint !== "index.html"
      || release.dependenciesSha256 !== manifest.dependencies.sha256
      || !(release.build?.preset === "wasm-release" || (runtimeBuildRequired && release.build?.preset === "wasm-release-asserts"))
      || (runtimeBuildRequired && release.runtimeBuildFingerprint !== manifest.runtimeBuild?.fingerprint)
      || release.build?.devapi !== false || release.build?.debug !== false
      || !["game", "reference-template"].includes(release.proof)
      || JSON.stringify(release.game) !== JSON.stringify(manifest.game)
      || manifest.entrypoint !== release.entrypoint) throw new Error("ZIP release metadata mismatch");
  if (manifest.releaseMetadataSha256 !== sha256(releaseBytes)) throw new Error("release metadata hash mismatch");
  const dependencies = validateDependencies(manifest.dependencies?.record);
  const runtimeBuild = runtimeBuildRequired ? validateRuntimeBuildRecord(manifest.runtimeBuild) : null;
  if (runtimeBuildRequired && release.build.preset !== runtimeBuild.profile?.preset) {
    throw new Error("ZIP release build preset does not match runtime build profile");
  }
  if (JSON.stringify(assetPacks) !== JSON.stringify(runtimeBuild?.assetPacks?.packs || [])) {
    throw new Error("ZIP asset pack declaration does not match the runtime build fingerprint");
  }
  requirePlatformSdkDependency(dependencies);
  if (manifest.dependencies.sha256 !== sha256(jsonBytes(dependencies))) throw new Error("dependency record hash mismatch");
  if (runtimeBuildRequired && !entries.get("runtime-build.json")?.equals(jsonBytes(runtimeBuild))) {
    throw new Error("runtime build record mismatch");
  }
  validateReopenedPayload(
    entries, manifest.target, resolve(studioRoot), runtimeBuildRequired, dependencies, release.game,
    crashStoragePrefix, runtimeScript, assetPacks,
  );
  const rows = [...entries].map(([path, bytes]) => ({ path, size: bytes.length, sha256: sha256(bytes) }));
  if (JSON.stringify(manifest.entries) !== JSON.stringify(rows)) throw new Error("artifact entry hash/size/path manifest mismatch");
  if (!entries.has("index.html") || !entries.has(release.entrypoint)) throw new Error("artifact entrypoint is missing");
  return manifest;
}

if (process.argv[1] && pathToFileURL(resolve(process.argv[1])).href === import.meta.url) {
  console.error("package_web.mjs is owned by the game CLI; from a game root use: node tools/game.mjs package --target itch");
  process.exitCode = 2;
}
