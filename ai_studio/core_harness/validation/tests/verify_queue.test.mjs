import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { once } from "node:events";
import test from "node:test";

import { enterVerifyQueue } from "../verify_queue.mjs";

const skip = ["win32", "linux"].includes(process.platform) ? false : "no self-cleaning endpoint";
const uniqueName = () => `ai-studio-verify-test-${randomUUID()}`;

test("a second run names the holder and starts only after it leaves", { skip }, async () => {
  const name = uniqueName();
  const events = [];
  const leaveFirst = await enterVerifyQueue({ name, label: "assets (pid 1)", env: {} });
  let announced;
  const waiting = new Promise((done) => { announced = done; });
  const second = enterVerifyQueue({ name, label: "features (pid 2)", env: {}, notify: (line) => { events.push(line); announced(); } })
    .then((leave) => { events.push("second entered"); return leave; });
  await waiting;
  events.push("first leaves");
  await leaveFirst();
  await (await second)();
  assert.match(events[0], /waiting for assets \(pid 1\)/);
  assert.deepEqual(events.slice(1), ["first leaves", "second entered"]);
});

test("a killed holder frees the queue", { skip, timeout: 30_000 }, async (t) => {
  const name = uniqueName();
  const module = new URL("../verify_queue.mjs", import.meta.url).href;
  const holder = spawn(process.execPath, ["--input-type=module", "-e",
    `import { enterVerifyQueue } from ${JSON.stringify(module)};
     await enterVerifyQueue({ name: ${JSON.stringify(name)}, label: "doomed" });
     console.log("held"); setInterval(() => {}, 1000);`], {
    // Under a real verify this process inherits the held marker, which would skip the queue.
    env: { ...process.env, AI_STUDIO_VERIFY_HELD: "" },
    stdio: ["ignore", "pipe", "inherit"],
  });
  t.after(() => holder.kill("SIGKILL"));
  await once(holder.stdout, "data");
  const next = enterVerifyQueue({ name, label: "next", env: {}, notify: () => holder.kill("SIGKILL") });
  await (await next)();
});

test("a hung holder delays the next run only up to the limit", { skip, timeout: 30_000 }, async () => {
  const name = uniqueName();
  const lines = [];
  const leave = await enterVerifyQueue({ name, label: "hung", env: {} });
  await (await enterVerifyQueue({ name, label: "next", env: {}, maxWaitMs: 300, notify: (line) => lines.push(line) }))();
  await leave();
  assert.match(lines.at(-1), /waited .* for hung; running now/);
});

test("a nested run does not wait for the run that started it", { skip }, async () => {
  const name = uniqueName();
  const env = {};
  const leave = await enterVerifyQueue({ name, label: "outer", env });
  await (await enterVerifyQueue({ name, label: "inner", env, notify: assert.fail }))();
  await leave();
  assert.deepEqual(env, {});
});
