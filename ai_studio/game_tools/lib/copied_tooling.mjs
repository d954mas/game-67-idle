import { existsSync } from "node:fs";
import { join } from "node:path";

// Some games keep their own web build and packaging tools in tools/ beside the
// shared CLI; their packager is the marker.
export function hasCopiedGameTooling(gameDir) {
  return existsSync(join(gameDir, "tools", "package_web.mjs"));
}
