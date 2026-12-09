// Finds the Steamworks SDK for a game's Steam build tree. The SDK lives outside
// every repository; see features/steam-platform/INSTALL.md.
import { existsSync, readdirSync } from "node:fs";
import { homedir } from "node:os";
import { join, resolve } from "node:path";

// Not STEAMWORKS_SDK_DIR: CMake defaults that cache variable from the env var of
// the same name, which would turn every fresh tree into the SDK variant.
export const SDK_ENV = "NT_STEAMWORKS_SDK";
// SteamAPI_InitEx, which steam-platform calls, arrived in SDK 1.58.
export const MIN_SDK_VERSION = 158;
const SDK_FOLDER = /^steamworks_sdk_(\d+)$/;

export function defaultSdkRoots(platform = process.platform, home = homedir()) {
  const roots = platform === "win32" ? ["C:/develop"] : [];
  return [...roots, join(home, "develop")];
}

// Mirrors the per-platform runtime and import library features/steam-platform/CMakeLists.txt requires.
export function sdkRequiredFiles(platform = process.platform, arch = process.arch) {
  const bin = "redistributable_bin";
  const files = ["public/steam/steam_api.h"];
  if (platform === "win32" && arch === "x64") files.push(`${bin}/win64/steam_api64.dll`, `${bin}/win64/steam_api64.lib`);
  else if (platform === "win32") files.push(`${bin}/steam_api.dll`, `${bin}/steam_api.lib`);
  else if (platform === "darwin") files.push(`${bin}/osx/libsteam_api.dylib`);
  else if (arch === "arm64") files.push(`${bin}/linuxarm64/libsteam_api.so`);
  else if (arch === "x64") files.push(`${bin}/linux64/libsteam_api.so`);
  else files.push(`${bin}/linux32/libsteam_api.so`);
  return files;
}

function missingFiles(dir, required, exists) {
  return required.filter((file) => !exists(join(dir, file)));
}

function listSdkFolders(root, list) {
  try {
    return list(root, { withFileTypes: true }).filter((entry) => entry.isDirectory()).map((entry) => entry.name);
  } catch {
    return [];
  }
}

function notFound(roots) {
  const where = roots.map((root) => `${root}/steamworks_sdk_<version>/sdk`).join(" or ");
  return `Steamworks SDK not found. Download SDK 1.${MIN_SDK_VERSION - 100} or newer from partner.steamgames.com ` +
    `(Downloads) and unpack it so that ${where} holds public/steam/steam_api.h, or set ${SDK_ENV} ` +
    "to the SDK's sdk folder for this shell, or pass --steam-sdk <sdk folder>.";
}

// Returns {dir, source}; source is "flag", "env" or "discovered". An explicit flag or
// env var that names a broken folder fails rather than falling back to discovery.
export function findSteamworksSdk({
  explicit, env = process.env, platform = process.platform, arch = process.arch,
  roots = defaultSdkRoots(platform), exists = existsSync, list = readdirSync,
} = {}) {
  const required = sdkRequiredFiles(platform, arch);
  const named = explicit ? { dir: explicit, source: "flag", label: "--steam-sdk" }
    : env[SDK_ENV] ? { dir: env[SDK_ENV], source: "env", label: SDK_ENV } : null;
  if (named) {
    const dir = resolve(named.dir);
    const missing = missingFiles(dir, required, exists);
    if (missing.length) {
      throw new Error(`${named.label}='${named.dir}' is not a usable Steamworks SDK: missing ${missing.join(", ")}. ` +
        "Point it at the sdk folder of the unpacked SDK (the one that holds public/ and redistributable_bin/).");
    }
    return { dir, source: named.source };
  }
  const candidates = roots.flatMap((root) => listSdkFolders(root, list).flatMap((name) => {
    const match = SDK_FOLDER.exec(name);
    return match ? [{ dir: resolve(root, name, "sdk"), version: Number(match[1]) }] : [];
  })).sort((a, b) => b.version - a.version);
  const rejected = [];
  for (const candidate of candidates) {
    if (candidate.version < MIN_SDK_VERSION) {
      rejected.push(`${candidate.dir} (older than 1.${MIN_SDK_VERSION - 100})`);
      continue;
    }
    const missing = missingFiles(candidate.dir, required, exists);
    if (!missing.length) return { dir: candidate.dir, source: "discovered" };
    rejected.push(`${candidate.dir} (missing ${missing.join(", ")})`);
  }
  throw new Error(notFound(roots) + (rejected.length ? ` Skipped: ${rejected.join("; ")}.` : ""));
}

// Takes `--steam` and `--steam-sdk <dir>` out of a native command's arguments.
// A Steam tree gets its own build folder so the standard tree stays the stub build;
// the standard tree pins the SDK path empty so a stray STEAMWORKS_SDK_DIR cannot reach it.
export function steamBuildOptions(args, findOptions = {}) {
  const rest = [...args];
  let explicit;
  const sdkIndex = rest.indexOf("--steam-sdk");
  if (sdkIndex >= 0) {
    explicit = rest[sdkIndex + 1];
    if (!explicit || explicit.startsWith("--")) throw new Error("--steam-sdk expects the SDK's sdk folder");
    rest.splice(sdkIndex, 2);
  }
  const steamIndex = rest.indexOf("--steam");
  const steam = steamIndex >= 0 || explicit !== undefined;
  if (steamIndex >= 0) rest.splice(steamIndex, 1);
  if (!steam) return { args: rest, sdk: null, cmakeFlags: ["-DSTEAMWORKS_SDK_DIR="], buildDirPrefix: "" };
  const { dir } = findSteamworksSdk({ ...findOptions, explicit });
  return { args: rest, sdk: dir, cmakeFlags: [`-DSTEAMWORKS_SDK_DIR=${dir.replaceAll("\\", "/")}`], buildDirPrefix: "steam-" };
}
