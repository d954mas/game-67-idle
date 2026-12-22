// One Studio verify at a time per machine: each run sizes its own worker pools, so
// overlapping runs from other sessions or worktrees oversubscribe the CPU and time out.
//
// The holder listens on an OS-owned endpoint. The OS drops it when the process dies,
// so there is no stale lock to detect.

import { createConnection, createServer } from "node:net";

const DEFAULT_NAME = "ai-studio-verify";
const RETRY_MS = 200;
// Longer than a healthy run: past this the holder is probably hung.
const MAX_WAIT_MS = 20 * 60_000;
// Set for the holder's children: a nested verify must not wait for its own parent.
const HELD_ENV = "AI_STUDIO_VERIFY_HELD";

function endpoint(name) {
  if (process.platform === "win32") return `\\\\.\\pipe\\${name}`;
  if (process.platform === "linux") return `\0${name}`;
  return null; // no self-cleaning endpoint here, so runs are not queued
}

function listen(path, label) {
  return new Promise((resolveListen) => {
    const sockets = new Set();
    const server = createServer((socket) => {
      sockets.add(socket);
      socket.on("error", () => {});
      socket.on("close", () => sockets.delete(socket));
      socket.write(`${label}\n`);
    });
    server.once("error", () => resolveListen(null));
    // Agent sandboxes run as another Windows user and must be able to wait on this pipe.
    // libuv would chmod a path for these flags, which an abstract Linux socket lacks.
    const shared = process.platform === "win32";
    server.listen({ path, readableAll: shared, writableAll: shared }, () => {
      server.unref();
      resolveListen(() => new Promise((done) => {
        server.close(() => done());
        for (const socket of sockets) socket.destroy();
      }));
    });
  });
}

// Resolves when the holder's connection ends or time is up; false when nobody could be reached.
function waitForHolder(path, timeoutMs, onHolder) {
  return new Promise((resolveWait) => {
    let reached = false;
    let text = "";
    const socket = createConnection(path);
    socket.setEncoding("utf8");
    const timer = setTimeout(() => socket.destroy(), timeoutMs);
    socket.on("connect", () => { reached = true; });
    socket.on("data", (chunk) => {
      const complete = text.includes("\n");
      text += chunk;
      if (!complete && text.includes("\n")) onHolder(text.slice(0, text.indexOf("\n")));
    });
    socket.on("error", () => {});
    socket.on("close", () => {
      clearTimeout(timer);
      resolveWait(reached);
    });
  });
}

export async function enterVerifyQueue({ label, name = DEFAULT_NAME, env = process.env, maxWaitMs = MAX_WAIT_MS, notify = (line) => console.error(line) } = {}) {
  const path = endpoint(name);
  if (!path || env[HELD_ENV]) return async () => {};
  const deadline = Date.now() + maxWaitMs;
  let unreachable = 0;
  let announced = "";
  for (;;) {
    const close = await listen(path, label);
    if (close) {
      env[HELD_ENV] = "1";
      return async () => {
        delete env[HELD_ENV];
        await close();
      };
    }
    const reached = await waitForHolder(path, Math.max(1, deadline - Date.now()), (holder) => {
      if (holder !== announced) notify(`verify: waiting for ${holder} (--no-wait runs now)`);
      announced = holder;
    });
    if (Date.now() >= deadline) {
      notify(`verify: waited ${Math.round(maxWaitMs / 60_000)} min for ${announced || "another run"}; running now`);
      return async () => {};
    }
    unreachable = reached ? 0 : unreachable + 1;
    // An older checkout run by another user owns the endpoint without letting us connect.
    if (unreachable >= 10) {
      notify("verify: another run holds the queue but cannot be reached; running now");
      return async () => {};
    }
    if (!reached) await new Promise((done) => setTimeout(done, RETRY_MS));
  }
}
