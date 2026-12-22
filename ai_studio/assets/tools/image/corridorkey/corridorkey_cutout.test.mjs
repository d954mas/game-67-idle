import assert from "node:assert/strict";
import test from "node:test";

import { isCorridorKeyGreenKey, isCorridorKeyMagentaKey } from "./corridorkey_cutout.mjs";

test("corridorkey green classifier: isCorridorKeyGreenKey accepts green, rejects magenta/neutral/blue/olive", () => {
  assert.equal(isCorridorKeyGreenKey([0, 255, 0]), true, "pure green screen");
  assert.equal(isCorridorKeyGreenKey([0, 200, 40]), true, "green screen with mild tint");
  assert.equal(isCorridorKeyGreenKey([255, 0, 255]), false, "magenta -> not green");
  assert.equal(isCorridorKeyGreenKey([60, 60, 66]), false, "neutral gray -> not green");
  assert.equal(isCorridorKeyGreenKey([0, 0, 255]), false, "blue -> not green");
  assert.equal(isCorridorKeyGreenKey([120, 120, 0]), false, "olive -> g not dominant over r");
  assert.equal(isCorridorKeyGreenKey([]), false, "malformed key -> not green");
});

test("corridorkey magenta classifier: isCorridorKeyMagentaKey accepts magenta, rejects green/neutral/blue/dim/insufficient-dominance", () => {
  assert.equal(isCorridorKeyMagentaKey([255, 0, 255]), true, "pure magenta screen");
  assert.equal(isCorridorKeyMagentaKey([200, 40, 200]), true, "magenta screen with mild tint");
  assert.equal(isCorridorKeyMagentaKey([0, 255, 0]), false, "green -> not magenta");
  assert.equal(isCorridorKeyMagentaKey([60, 66, 60]), false, "neutral gray -> not magenta");
  assert.equal(isCorridorKeyMagentaKey([0, 0, 255]), false, "blue -> not magenta (r not dominant)");
  assert.equal(isCorridorKeyMagentaKey([100, 0, 100]), false, "dim magenta below the MIN floor");
  assert.equal(isCorridorKeyMagentaKey([130, 100, 130]), false, "insufficient dominance over green");
  assert.equal(isCorridorKeyMagentaKey([]), false, "malformed key -> not magenta");
});
