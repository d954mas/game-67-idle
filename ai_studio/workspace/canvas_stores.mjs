// Canvas, the image editor, is retired, but private games still keep its project folders:
// they hold source images, some behind a junction to an external root. The privacy preflight
// compares their bytes against the public index, so the registration stays.
import { isAbsolute, resolve } from "node:path";

import { loadStudioLocalConfig } from "../config.mjs";

function looksAbsolute(value) {
  return isAbsolute(value) || /^[a-zA-Z]:[\\/]/.test(value);
}

export function canvasPrivateGameProjectsRoots(root) {
  const raw = (loadStudioLocalConfig(root) || {}).canvasPrivateGameProjectsRoots;
  if (raw === undefined) return new Map();
  if (!raw || Array.isArray(raw) || typeof raw !== "object") {
    throw new Error("canvasPrivateGameProjectsRoots must be an object");
  }
  const roots = new Map();
  const ids = new Set();
  for (const [rawGameId, rawPath] of Object.entries(raw)) {
    const gameId = rawGameId.trim();
    const path = typeof rawPath === "string" ? rawPath.trim() : "";
    const key = process.platform === "win32" ? gameId.toLowerCase() : gameId;
    if (!/^[a-z][a-z0-9-]*$/.test(gameId)) {
      throw new Error("canvasPrivateGameProjectsRoots has an invalid game id");
    }
    if (ids.has(key)) throw new Error("canvasPrivateGameProjectsRoots has duplicate game ids");
    if (!path || !looksAbsolute(path)) {
      throw new Error(`canvasPrivateGameProjectsRoots.${gameId} must be an absolute path`);
    }
    ids.add(key);
    roots.set(gameId, resolve(path));
  }
  return roots;
}
