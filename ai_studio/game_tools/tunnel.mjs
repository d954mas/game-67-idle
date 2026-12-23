#!/usr/bin/env node
// A public link to a folder of this PC, for a phone or another device:
//
//   node tools/game.mjs tunnel [--target <portal>] [--assert-text]   the game's web build
//   node ai_studio/game_tools/tunnel.mjs --dir <folder>              any other page
//
// It prints `TUNNEL_URL https://...` once the address answers and holds the tunnel until
// it is stopped. The link has no password: serve only files anyone may see. The page needs
// relative URLs, and every run gets a new address.
import { createServer } from "node:http";
import { createReadStream, existsSync } from "node:fs";
import { stat } from "node:fs/promises";
import { spawn } from "node:child_process";
import { delimiter, join, normalize, resolve, sep } from "node:path";
import { pathToFileURL } from "node:url";
import { mimeType } from "../core_harness/tool_lib/mime.mjs";

// The installer's folder is checked too: a shell opened before the install has the old PATH.
function findCloudflared(env = process.env) {
  const name = process.platform === "win32" ? "cloudflared.exe" : "cloudflared";
  const installed = [env["ProgramFiles(x86)"], env.ProgramFiles].filter(Boolean).map((dir) => join(dir, "cloudflared"));
  const found = [...(env.PATH || env.Path || "").split(delimiter).filter(Boolean), ...installed]
    .map((dir) => join(dir, name)).find((path) => existsSync(path));
  if (found) return found;
  throw new Error("cloudflared is not installed; on Windows run: winget install --id Cloudflare.cloudflared");
}

function startServer(dir) {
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
  return new Promise((ok) => server.listen(0, "127.0.0.1", () => ok(server)));
}

// cloudflared names the address before it resolves, and a tunnel can register without its
// name reaching DNS for several minutes, so an address counts only once it has answered.
async function waitUntilAnswers(url, { timeoutMs = 600000, pauseMs = 5000 } = {}) {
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

// Resolves when the tunnel is stopped, rejects when it could not be opened.
export async function holdTunnel(dir) {
  const root = resolve(dir);
  if (!existsSync(join(root, "index.html"))) throw new Error(`no index.html in ${root}`);
  const bin = findCloudflared();
  const server = await startServer(root);
  const local = `http://127.0.0.1:${server.address().port}`;
  console.error(`serving ${root} on ${local}`);
  const cf = spawn(bin, ["tunnel", "--url", local], { stdio: ["ignore", "pipe", "pipe"] });
  const stop = () => cf.kill();
  process.on("SIGINT", stop);
  process.on("SIGTERM", stop);
  process.on("exit", stop);
  try {
    await new Promise((closed, failed) => {
      let url = "";
      let answered = false;
      const scan = (chunk) => {
        const found = String(chunk).match(/https:\/\/[a-z0-9-]+\.trycloudflare\.com/);
        if (!found || url) return;
        url = found[0];
        console.error("waiting for the address to answer; Cloudflare may take several minutes");
        waitUntilAnswers(url).then((reason) => {
          if (reason) return failed(new Error(`the tunnel address does not answer: ${reason}`));
          answered = true;
          console.log(`TUNNEL_URL ${url}`);
        });
      };
      cf.stdout.on("data", scan);
      cf.stderr.on("data", scan);
      cf.on("error", failed);
      cf.on("exit", (code) => answered ? closed() : failed(new Error(`cloudflared stopped before the link answered (${code})`)));
    });
  } finally {
    stop();
    server.close();
    server.closeAllConnections();
    process.off("SIGINT", stop);
    process.off("SIGTERM", stop);
    process.off("exit", stop);
  }
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  const [option, dir, ...rest] = process.argv.slice(2);
  if (option !== "--dir" || !dir || rest.length) {
    console.error("usage: node ai_studio/game_tools/tunnel.mjs --dir <folder>");
    process.exit(2);
  }
  holdTunnel(dir).then(() => process.exit(0), (error) => { console.error(error.message); process.exit(1); });
}
