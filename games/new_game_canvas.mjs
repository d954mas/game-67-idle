// Replacing a private game must not lose the project folder of the retired Canvas editor:
// it can hold the only copy of source images, and Git ignores it.
import { existsSync, mkdirSync, renameSync, rmSync } from "node:fs";
import { dirname, join } from "node:path";

const PRIVATE_CANVAS_PROJECTS_REL = join(".ai_studio", "canvas", "projects");

export function transferPrivateCanvasStore(backupGameDir, publishedGameDir) {
  const source = join(backupGameDir, PRIVATE_CANVAS_PROJECTS_REL);
  if (!existsSync(source)) return null;
  const target = join(publishedGameDir, PRIVATE_CANVAS_PROJECTS_REL);
  rmSync(target, { recursive: true, force: true });
  mkdirSync(dirname(target), { recursive: true });
  renameSync(source, target);
  return { source, target };
}

export function rollbackPrivateCanvasStoreTransfer(transfer) {
  if (!transfer || !existsSync(transfer.target)) return;
  if (existsSync(transfer.source)) {
    throw new Error(`private Canvas rollback target already exists: ${transfer.source}`);
  }
  mkdirSync(dirname(transfer.source), { recursive: true });
  renameSync(transfer.target, transfer.source);
}
