// tg ui against the real console built for the host (rig.ts).
import assert from "node:assert/strict";
import { appendFileSync, existsSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { linuxC } from "../../../../host/testing.ts";
import { device } from "../../../../host/core/src/contract.ts";
import { checkUi, deviceTransport, parseUiState, runUiCommand, runUiScript, tokenize, UiDriver, UiError } from "../../../../host/core/src/ui.ts";
import { tmpDir } from "../../../../host/leftovers.ts";
import { buildConsole, Rig, withRig as withRigIn } from "./rig.ts";

const { after, before, test } = linuxC;

const TMP = tmpDir("uidrive-");
const BIN = join(TMP, "tinkerglass_settings");

before(() => buildConsole(BIN));
after(() => rmSync(TMP, { recursive: true, force: true }));

const withRig = (fn: (rig: Rig, d: UiDriver) => Promise<void>, allow: string[] = []) => withRigIn(TMP, BIN, fn, allow);

test("the console reports what it shows: rail, rows, selection, a dialog, closed", async () => {
  await withRig(async (rig, d) => {
    const s = await d.open();
    assert.equal(s.app, "settings");
    assert.equal(s.focus, "rail");
    assert.deepEqual(s.path, ["Home"]);
    assert.deepEqual(s.rail.map((r) => r.label), ["Home", "Apps", "Settings", "Logs", "System"]);
    const text = readFileSync(rig.run(device.files.ui_state), "utf8");
    assert.match(text, /^tgui\t1\nseq\t\d+\nreq\thost-\S+\npid\t\d+\napp\tsettings\nopen\t1\nkeys\t0\n/);
    await d.tab("System");
    await d.select("Stop Tinkerglass until reboot");
    const sys = d.state!;
    assert.equal(sys.focus, "content");
    assert.equal(sys.items.find((i) => i.index === sys.sel)?.label, "Stop Tinkerglass until reboot");
    assert.ok(sys.items.every((i) => i.danger && i.selectable));
    await d.close();
    assert.equal(d.state?.open, false);
  });
});

test("a command in a new process (a new driver) reads the state before its first key", async () => {
  await withRig(async (rig, d) => {
    await d.open();
    const fresh = new UiDriver(rig.transport);
    assert.match(await runUiCommand(fresh, ["tab", "Apps"]), /settings: Apps/);
    assert.match(await runUiCommand(new UiDriver(rig.transport), ["go", "Settings/Level"]), /Settings \/ Level/);
  });
});

test("every key is acknowledged: a key that changes nothing on screen still moves the count", async () => {
  await withRig(async (_rig, d) => {
    const s = await d.open();
    await d.press(["UP", "UP", "UP"]);   // the rail's top: nothing changes but the count
    assert.equal(d.state!.keys, s.keys + 3);
    assert.equal(d.state!.tab, 0);
  });
});

test("a screen that does not change is not written again while a host asks", async () => {
  await withRig(async (rig, d) => {
    await d.open();
    await d.press(["DOWN"]);
    const before = readFileSync(rig.run(device.files.ui_state), "utf8");
    await new Promise((r) => setTimeout(r, 1500));
    assert.equal(readFileSync(rig.run(device.files.ui_state), "utf8"), before);
  });
});

test("go, set and back: a live choice, a toggle, a slider and a picker, each checked and saved", async () => {
  await withRig(async (rig, d) => {
    const s = await d.go("Settings/Background");
    assert.deepEqual(s.path, ["Settings", "Background"]);
    assert.equal(s.page, true);
    await d.set("Screensaver", "Background");
    assert.match(rig.conf("background"), /screensaver=Background/);
    // a quoted term keeps its spaces through the command line
    assert.equal(await runUiCommand(d, tokenize('expect row:"Screensaver"=Background note!="x y"')), "ok: row:Screensaver=Background note!=x y");
    await d.set("Clock", "on");
    assert.match(rig.conf("background"), /clock=1/);
    await d.set("Style", "f");
    assert.equal(d.state!.modal, null);
    assert.match(rig.conf("background"), /style=f/);
    await d.set("Screensaver", "DJI pictures");
    assert.match(rig.conf("background"), /screensaver=DJI pictures/);
    await assert.rejects(d.set("Screensaver", "Nope"), /no option "Nope" \(options: DJI pictures, Background, My picture\)/);

    await d.go("Settings/Level");
    assert.deepEqual(d.state!.path, ["Settings", "Level"]);
    await d.set("Volume", "35");
    assert.match(rig.conf("level"), /volume=35/);
    await d.set("Volume", "40%");
    assert.match(rig.conf("level"), /volume=40/);
    await assert.rejects(d.set("Volume", "37"), /"Volume" moves in steps of 5: 37 is not one of them/);
    await d.set("Volume", "40");

    // a staged (not live) value: Back applies it and asks for the reload
    await d.go("Settings/Background");
    await d.set("Background", "Stars");
    assert.doesNotMatch(rig.conf("background"), /picture=/);
    await d.back();
    assert.match(rig.conf("background"), /picture=Stars/);
    assert.equal(d.state!.note, "Applied");
  });
});

test("the Logs filter pills: Left/Right among them, a value set through their list", async () => {
  await withRig(async (_rig, d) => {
    await d.go("Logs");
    await d.set("Warnings + errors", "Errors");
    assert.equal(checkUi(d.state, "rail=Logs sel=Errors nomodal"), null);
  });
});

test("OK on a row or dialog button marked dangerous is refused unless allowed, and sends no key", async () => {
  await withRig(async (rig, d) => {
    await d.go("System");
    await d.select("Reboot goggles");
    const sent = rig.keys().length;
    await assert.rejects(d.ok(), (e: UiError) => /refused: "Reboot goggles" is marked dangerous/.test(e.message) && e.state !== null);
    await assert.rejects(d.press(["UP", "OK"]), /refused/);
    assert.equal(rig.keys().length, sent + 1, "only the UP went out");
    assert.ok(!existsSync(rig.run(device.files.power_req)));
  });
  await withRig(async (rig, d) => {
    await d.go("System/Reboot goggles");
    assert.equal(d.state!.modal?.kind, "dialog");
    assert.equal(d.state!.modal?.sel, 1, "a dangerous dialog opens on Cancel");
    await d.select("Reboot");
    await assert.rejects(d.ok(), /refused: OK would confirm "Reboot the goggles\?"/);
    await d.select("Cancel");
    await d.ok();
    assert.equal(d.state!.modal, null);
    assert.ok(!existsSync(rig.run(device.files.power_req)));
  }, ["Reboot goggles"]);
});

test("a key that was not ours stops the next press: the row OK was meant for may be gone", async () => {
  await withRig(async (rig, d) => {
    await d.go("System");
    await d.select("Stop Tinkerglass until reboot");
    const s = d.state!;
    appendFileSync(rig.fifo, "DOWN\n");   // someone on the joystick: the selection moves to a dangerous row
    const end = Date.now() + 3000;
    while (Date.now() < end && (await new UiDriver(rig.transport).read())?.keys === s.keys) await new Promise((r) => setTimeout(r, 30));
    const sent = rig.keys().length;
    await assert.rejects(d.press(["OK"], { guard: false }), /the app took a key that tg ui did not press/);
    assert.equal(rig.keys().length, sent, "no key went out");
    assert.equal(d.state!.keys, s.keys + 1, "the driver has the state as it is now");
  });
});

test("a field cut at 240 bytes ends on a whole character", async () => {
  await withRig(async (rig, d) => {
    const text = `error ${"a".repeat(233)}`;   // 239 bytes, then a two-byte character across the cut
    writeFileSync(join(rig.root, "data/tinkerglass/log", device.files.log), `${text}\u00e9 and more\n`);
    await d.open();
    const s = await d.tab("Logs");
    assert.deepEqual(s.items.filter((i) => i.kind === "log").map((i) => i.label), [text]);
  });
});

test("no key goes out while the console is closed: keys would reach the UI underneath", async () => {
  await withRig(async (rig, d) => {
    await d.open();
    await d.close();
    const sent = rig.keys().length;
    await assert.rejects(d.press(["DOWN"]), /not pressing DOWN: no app of ours has the screen/);
    // a batch whose first key closes the console stops there
    await d.open();
    const before = rig.keys().length;
    const r = await d.t.press(["BACK", "DOWN", "OK"], { pid: d.state!.pid, keys: d.state!.keys, dropped: d.state!.dropped });
    assert.equal(r.stop, "closed");
    assert.deepEqual(rig.keys().slice(before), ["BACK"]);
    assert.ok(sent <= before);
  });
});

test("scripts: one command per line, expect and wait checked, stop at the first failure", async () => {
  await withRig(async (rig, d) => {
    const log: string[] = [];
    const steps = await runUiScript(d, [
      "# tour",
      "open",
      "go Settings/Level",
      "expect path=Settings/Level row:Volume=40",
      "set Volume 50",
      "wait row:Volume=50% --timeout=2000",
      "expect row:Volume=45",
      "set Volume 60",
    ].join("\n"), (s) => log.push(s));
    assert.deepEqual(steps.map((s) => s.ok), [true, true, true, true, true, false]);
    assert.match(steps[5].error!, /expected row:Volume=45: row:Volume is "50%"/);
    assert.match(rig.conf("level"), /volume=50/);
  });
});

test("the request: no state before it, none written after it is withdrawn, an old host's state is no answer", async () => {
  await withRig(async (rig, d) => {
    await d.open();
    assert.ok(existsSync(rig.run(device.files.ui_state_req)));
    await d.end();
    assert.ok(!existsSync(rig.run(device.files.ui_state_req)) && !existsSync(rig.run(device.files.ui_state)));
    appendFileSync(rig.fifo, "DOWN\n");   // a key the console takes with no host asking
    await new Promise((r) => setTimeout(r, 300));
    assert.ok(!existsSync(rig.run(device.files.ui_state)), "nothing written without a request");
    const other = new UiDriver(rig.transport);
    assert.equal((await other.read())?.tab, 1, "a new request gets the state at once, without a key");
    const stale = new UiDriver({ ...deviceTransport(rig.dev, "another-host") , launch: rig.transport.launch });
    writeFileSync(rig.run(device.files.ui_state_req), "older-host\n");
    assert.equal((await stale.read())?.req, "another-host", "each host waits for an answer to its own request");
  });
});

test("a connection lost during a press or a read: reconnect, read the key count back, never press twice", async () => {
  await withRig(async (rig, d) => {
    const s = await d.open();
    rig.lose = { match: /done=0/ };
    await d.press(["DOWN", "DOWN"]);
    assert.ok(rig.reconnects >= 1);
    assert.equal(d.state!.keys, s.keys + 2);
    assert.equal(d.state!.tab, 2);
    assert.deepEqual(rig.keys().slice(-2), ["DOWN", "DOWN"], "the lost answer did not send the keys again");
    rig.lose = { match: /@@state/, before: true };
    assert.equal((await d.read())?.tab, 2);
    assert.ok(rig.reconnects >= 2);
  });
});

test("the state parser: a missing or foreign file is no state; a closed app has no path", () => {
  assert.equal(parseUiState(""), null);
  assert.equal(parseUiState("hello\n"), null);
  const closed = parseUiState("tgui\t1\nseq\t9\npid\t5\napp\tsettings\nopen\t0\nkeys\t3\ndropped\t0\n")!;
  assert.equal(closed.open, false);
  assert.deepEqual(closed.path, []);
  assert.match(checkUi(closed, "open")!, /closed/);
  assert.equal(checkUi(closed, "closed"), null);
});
