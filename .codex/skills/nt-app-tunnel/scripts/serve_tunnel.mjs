#!/usr/bin/env node
// Serve a local directory and expose it on a public URL via a cloudflared quick
// tunnel — so the lead can view/test/play an app from a phone or another device.
//
// Run as a BACKGROUND task; it prints `TUNNEL_URL <https://...trycloudflare.com>`
// once the address answers, then stays alive holding the tunnel. Stop the background task to
// tear it down (kills cloudflared + closes the server).
//
//   node .codex/skills/nt-app-tunnel/scripts/serve_tunnel.mjs --dir tmp/asset-review-ll
//   node .codex/skills/nt-app-tunnel/scripts/serve_tunnel.mjs --dir <wasm-build-dir> --port 8910
//
// Caveats: the URL is PUBLIC and unauthenticated while running — do not expose
// secrets. Quick tunnels are ephemeral (new URL each run). Serve self-contained
// content (relative URLs / wasm build dir); file:// references won't work remotely.
import { createServer } from "node:http";
import { createReadStream, existsSync } from "node:fs";
import { stat } from "node:fs/promises";
import { spawn } from "node:child_process";
import { delimiter, join, normalize, resolve, sep } from "node:path";
import { pathToFileURL } from "node:url";
import { mimeType } from "../../../../ai_studio/core_harness/tool_lib/mime.mjs";

function parseArgs(argv) {
  const a = { dir: "", port: 0, bin: "" };
  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    const next = argv[i + 1];
    if (next === undefined || next.startsWith("--")) throw new Error(`missing value for ${arg}`);
    i += 1;
    if (arg === "--dir") a.dir = next;
    else if (arg === "--port") a.port = Number(next);
    else if (arg === "--bin") a.bin = next;
    else throw new Error(`unknown option: ${arg}`);
  }
  if (!a.dir) throw new Error("missing --dir <directory to serve>");
  if (!a.port) a.port = 8700 + Math.floor((process.pid % 200));
  return a;
}

// The installer's folder is checked too: a shell opened before the install has the old PATH.
export function findCloudflared(bin = "", env = process.env) {
  if (bin) {
    if (existsSync(bin)) return bin;
    throw new Error(`--bin not found: ${bin}`);
  }
  const name = process.platform === "win32" ? "cloudflared.exe" : "cloudflared";
  const installed = [env["ProgramFiles(x86)"], env.ProgramFiles].filter(Boolean).map((dir) => join(dir, "cloudflared"));
  const found = [...(env.PATH || env.Path || "").split(delimiter).filter(Boolean), ...installed]
    .map((dir) => join(dir, name)).find((path) => existsSync(path));
  if (found) return found;
  throw new Error("cloudflared is not installed; on Windows run: winget install --id Cloudflare.cloudflared");
}

export function startServer(dir, port) {
  const root = resolve(dir);
  const server = createServer(async (req, res) => {
    try {
      let rel = decodeURIComponent(req.url.split("?")[0]);
      if (rel === "/" || rel === "") rel = "/index.html";
      const full = normalize(join(root, rel));
      if (full !== root && !full.startsWith(root + sep)) { res.writeHead(403); return res.end("forbidden"); }
      const st = await stat(full).catch(() => null);
      const target = st && st.isDirectory() ? join(full, "index.html") : full;
      if (!existsSync(target)) { res.writeHead(404); return res.end("not found"); }
      res.writeHead(200, { "content-type": mimeType(target), "cache-control": "no-cache" });
      createReadStream(target).pipe(res);
    } catch (e) {
      res.writeHead(500); res.end(String(e.message));
    }
  });
  return new Promise((ok) => server.listen(port, "127.0.0.1", () => ok(server)));
}

// cloudflared names the address before it resolves, and a tunnel can register without its
// name ever reaching DNS, so an address counts only once it has answered.
export async function waitUntilAnswers(url, { timeoutMs = 90000, pauseMs = 5000 } = {}) {
  const deadline = Date.now() + timeoutMs;
  let reason = "";
  while (Date.now() < deadline) {
    await new Promise((ok) => setTimeout(ok, pauseMs));
    try {
      const res = await fetch(url, { signal: AbortSignal.timeout(10000) });
      if (res.ok) return "";
      reason = `HTTP ${res.status}`;
    } catch (e) { reason = e.cause?.code || e.message; }
  }
  return reason || "no answer";
}

async function main() {
  const a = parseArgs(process.argv.slice(2));
  if (!existsSync(resolve(a.dir))) throw new Error(`--dir not found: ${resolve(a.dir)}`);
  const bin = findCloudflared(a.bin);
  await startServer(a.dir, a.port);
  process.stderr.write(`serving ${resolve(a.dir)} on http://127.0.0.1:${a.port}\n`);

  const cf = spawn(bin, ["tunnel", "--url", `http://127.0.0.1:${a.port}`], { stdio: ["ignore", "pipe", "pipe"] });
  let printed = false;
  const scan = (buf) => {
    const m = String(buf).match(/https:\/\/[a-z0-9-]+\.trycloudflare\.com/);
    if (!m || printed) return;
    printed = true;
    waitUntilAnswers(m[0]).then((reason) => {
      if (!reason) { process.stdout.write(`TUNNEL_URL ${m[0]}\n`); return; }
      process.stderr.write(`the tunnel address does not answer: ${reason}\n`);
      cf.kill();
      process.exit(1);
    });
  };
  cf.stdout.on("data", scan);
  cf.stderr.on("data", scan);
  cf.on("exit", (code) => { process.stderr.write(`cloudflared exited (${code})\n`); process.exit(code || 0); });

  const shutdown = () => { try { cf.kill(); } catch {} process.exit(0); };
  process.on("SIGINT", shutdown);
  process.on("SIGTERM", shutdown);
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  main().catch((e) => { console.error(e.message); process.exit(1); });
}
