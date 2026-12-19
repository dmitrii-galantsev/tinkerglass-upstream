import assert from "node:assert/strict";
import { test } from "node:test";
import { parseUiState, runUiCommand, UiDriver, type UiState, type UiTransport } from "../src/ui.ts";

const pane = (view: "pane" | "message", extra = "") => parseUiState(
  `tgui\t1\nreq\tr\nseq\t1\npid\t7\napp\tcore.settings\nopen\t1\nview\t${view}\ntitle\t${view === "message" ? "Starting" : "Settings"}\ntab\t0\nrail\t0\tSettings\t\nfocus\trail\n${extra}`) as UiState;

/** A transport whose reads answer from a script, the last answer repeating. */
function transport(answers: (UiState | null)[]) {
  let reads = 0, launched = 0;
  const t: UiTransport = {
    read: async () => answers[Math.min(reads++, answers.length - 1)],
    press: async () => { throw new Error("no keys here"); },
    launch: async () => { launched++; },
    end: async () => {},
  };
  return { t, reads: () => reads, launched: () => launched };
}

test("ui go waits out the Starting message pane instead of failing on it", async () => {
  const { t, launched } = transport([pane("message"), pane("message"), pane("message"), pane("pane")]);
  const d = new UiDriver(t);
  const s = await d.go("Settings");
  assert.equal(s.view, "pane");
  assert.equal(launched(), 0, "the console that was already starting is not started again");
});

test("ui state waits for an app that was just started to write its state", async () => {
  const { t } = transport([null, null, pane("pane")]);
  assert.match(await runUiCommand(new UiDriver(t), ["state"]), /core\.settings: Settings/);
});

test("the wait is bounded: a message that stays is reported, no app at all is still no app", async () => {
  const stuck = transport([pane("message")]);
  const t0 = Date.now();
  const s = await new UiDriver(stuck.t).settle(300, 300);
  assert.equal(s?.view, "message");
  assert.ok(Date.now() - t0 < 1500);
  const none = transport([null]);
  assert.equal(await new UiDriver(none.t).settle(300, 200), null);
  assert.ok(none.reads() > 1, "it asked more than once");
});
