import { setTimeout as delay } from "node:timers/promises";
import { launchHeadlessChrome } from "./package_web_smoke.mjs";

const WATCH_SDK = `(() => {
  const calls = window.__readinessProbeCalls = [];
  let backend;
  Object.defineProperty(window, "__platformSdkInternalBackend", {
    configurable: true,
    get: () => backend,
    set(value) {
      backend = value;
      for (const key of ["gameLoadingFinished", "gameReady", "gameplayStart"]) {
        const method = value[key];
        if (typeof method === "function") {
          value[key] = function (...args) { calls.push(key); return method.apply(this, args); };
        }
      }
    }
  });
})()`;

const SNAPSHOT = `(() => {
  const visible = id => {
    const el = document.getElementById(id);
    return Boolean(el && el.getClientRects().length && getComputedStyle(el).visibility !== "hidden");
  };
  return { calls: window.__readinessProbeCalls || [], loading: visible("game-loading-overlay"),
    failure: visible("runtime-overlay"), retry: visible("runtime-reload"), document: performance.timeOrigin };
})()`;

export async function verifyAssetReadiness({ url, asset, timeoutMs = 60000, expectedAttempts, expectSdkReady = true }) {
  const origin = new URL(url).origin;
  const assetUrl = new URL(asset, url);
  if (assetUrl.origin !== origin) throw new Error("readiness asset must belong to the served game");
  const deadline = Date.now() + timeoutMs;
  const chrome = await launchHeadlessChrome({ deadline, profilePrefix: "ai-studio-readiness",
    args: ["--enable-unsafe-swiftshader", "--use-angle=swiftshader", "--disable-dev-shm-usage"] });
  const { client } = chrome;
  const call = (method, params = {}) => client.call(method, params, deadline);
  async function evaluate(expression) {
    const reply = await call("Runtime.evaluate", { expression, returnByValue: true });
    if (reply.exceptionDetails) throw new Error(reply.exceptionDetails.exception?.description || reply.exceptionDetails.text);
    return reply.result.value;
  }
  let phase = "hold", held = null, requestError = null, failures = 0;
  let recoveryAttempts = 0;
  async function handleRequest({ requestId, request }) {
    const requestUrl = new URL(request.url);
    if (requestUrl.origin !== origin) return call("Fetch.failRequest", { requestId, errorReason: "BlockedByClient" });
    if (requestUrl.pathname === assetUrl.pathname) {
      if (phase === "hold") { held = requestId; return; }
      if (phase === "recover") recoveryAttempts++;
      if (phase === "fail" || (phase === "recover" && recoveryAttempts < (expectedAttempts ?? 1))) {
        if (phase === "fail") failures++;
        return call("Fetch.fulfillRequest", { requestId, responseCode: 503, body: "" });
      }
    }
    return call("Fetch.continueRequest", { requestId });
  }
  async function until(label, condition) {
    while (Date.now() < deadline) {
      if (requestError) throw requestError;
      const result = await condition();
      if (result) return result;
      await delay(60);
    }
    throw new Error(`readiness: timed out waiting for ${label}`);
  }
  function assertBlocked(s, where) {
    if (!s.loading || s.failure || s.calls.length) throw new Error(`readiness: premature transition ${where}: ${JSON.stringify(s)}`);
  }
  try {
    client.on("Fetch.requestPaused", (event) => { handleRequest(event).catch(error => { requestError = error; }); });
    await call("Page.enable");
    await call("Network.enable");
    await call("Network.setCacheDisabled", { cacheDisabled: true });
    await call("Fetch.enable", { patterns: [{ urlPattern: "http*" }] });
    await call("Page.addScriptToEvaluateOnNewDocument", { source: WATCH_SDK });
    await call("Page.navigate", { url });
    await until("required asset request", () => held);
    await call("Input.dispatchKeyEvent", { type: "keyDown", key: "w", code: "KeyW", windowsVirtualKeyCode: 87 });
    await call("Input.dispatchKeyEvent", { type: "keyUp", key: "w", code: "KeyW", windowsVirtualKeyCode: 87 });
    await delay(1000);
    const blocked = await evaluate(SNAPSHOT);
    assertBlocked(blocked, "while asset was delayed");
    phase = "fail";
    await handleRequest({ requestId: held, request: { url: assetUrl.href } });
    held = null;
    const failure = await until("visible asset failure and retry control", async () => {
      const s = await evaluate(SNAPSHOT);
      if (s.calls.length) throw new Error(`readiness: SDK signalled during asset failure: ${s.calls}`);
      return s.failure && s.retry && s;
    });
    if (expectedAttempts !== undefined && failures !== expectedAttempts) {
      throw new Error(`readiness: expected ${expectedAttempts} failed requests, observed ${failures}`);
    }
    phase = "hold";
    await evaluate('document.getElementById("runtime-reload").click()');
    await until("retry to request the asset again", () => held);
    const retry = await evaluate(SNAPSHOT);
    assertBlocked(retry, "on retry");
    if (retry.document === failure.document || retry.failure) throw new Error("readiness: retry did not recover into a fresh loading screen");
    phase = "recover";
    await handleRequest({ requestId: held, request: { url: assetUrl.href } });
    const ready = await until("first playable frame after retry", async () => {
      const s = await evaluate(SNAPSHOT);
      if (s.failure || s.document !== retry.document) throw new Error("readiness: recovery left the current loading session");
      return !s.loading && (!expectSdkReady || s.calls.includes("gameReady")) && s;
    });
    if (JSON.stringify(ready.calls) !== JSON.stringify(expectSdkReady ? ["gameLoadingFinished", "gameReady"] : [])) {
      throw new Error(`readiness: unexpected SDK transition after recovery: ${ready.calls}`);
    }
    if (expectedAttempts !== undefined && recoveryAttempts !== expectedAttempts) {
      throw new Error(`readiness: expected success on attempt ${expectedAttempts}, observed ${recoveryAttempts}`);
    }
    return { asset, failedRequests: failures, successfulAttempt: recoveryAttempts, recovered: true, calls: ready.calls };
  } finally {
    await chrome.close();
  }
}
