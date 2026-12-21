import clockContract from "../../../contract/clock.json" with { type: "json" };
import type { Device, ShellResult } from "../src/device.ts";

const C = clockContract.clock;
export const utc = (y: number, mo: number, d: number, h: number, mi: number, s: number) => Date.UTC(y, mo - 1, d, h, mi, s) / 1000;

export const OK_OUT = "failed count: 0/1\nresp_len 1\nresp_data: 00\n";

/** A goggles whose shell understands the commands setClock sends. duss_shell writes its config
 *  into DJI's directory unless it runs in the private namespace clockScript sets up. */
export class ClockGoggles implements Device {
  readonly label = "fake";
  readonly commands: string[] = [];
  epoch = utc(2026, 9, 20, 12, 0, 0);
  /** DJI's own duss_shell.conf; null: none */
  conf: string | null = null;
  /** writes into DJI's directory */
  djiWrites = 0;
  /** duss_shell's lock file for our role, and whether another duss_shell holds it */
  flock = false;
  flockHeld = false;
  /** lock files of other roles (DJI's) */
  otherFlocks = ["/tmp/dji_mb_ctrl_0x9000e03.flock"];
  log: string[] = ["01-01 00:00:01.000 I/X: unrelated", "09-20 12:00:00.000 I/TIME_SYNC: TIME_SYNC: sync time to GFSK success"];
  isolateFails = false;
  configFails = false;
  /** whole seconds the config step takes */
  configS = 0;
  sendOut = OK_OUT;
  /** what the call does to the RTC log and clock when it succeeds */
  writesRtc = true;
  sent: string | null = null;
  /** exit code of msg_send; a stopped GFSK agent answers 160 with `host no response` */
  sendCode = 0;

  /** the epoch a payload sets: local time and the offset in minutes east */
  private decode(hex: string): number {
    const b = Buffer.from(hex, "hex");
    return utc(b.readUInt16LE(0), b[2], b[3], b[4], b[5], b[6]) - b.readInt16LE(7) * 60;
  }

  private send(hex: string): ShellResult {
    this.sent = hex;
    this.flock = true;
    if (this.sendOut === OK_OUT && this.writesRtc) {
      this.log.push(`12-19 12:00:00.${this.log.length} I/TIME_SYNC: ${C.sync_log}`);
      this.epoch = this.decode(this.sent);
    }
    return { out: this.sendOut, code: this.sendCode };
  }

  /** clockScript's one call */
  private script(cmd: string): ShellResult {
    const had = this.flock;
    if (this.isolateFails || !cmd.includes(`mount -t tmpfs`)) return { out: "unshare: Operation not permitted\n", code: 1 };
    const payloads = /tgclock((?: [0-9a-f]{18})+)\n/.exec(cmd)![1].trim().split(" ");
    if (this.configFails) return { out: "tgclock isolated\nduss_shell: cannot open\n", code: 91 };
    if (this.configS >= payloads.length) return { out: "tgclock isolated\n", code: 92 };
    const r = this.send(payloads[this.configS]);
    let out = `tgclock isolated\ntgclock sent=${this.configS}\n${r.out}`;
    if (!had && this.flock && !this.flockHeld) this.flock = false;
    if (!had && this.flock && this.flockHeld) out += `tgclock: ${C.flock} left: another duss_shell holds it\n`;
    return { out, code: r.code };
  }

  async sh(cmd: string): Promise<ShellResult> {
    this.commands.push(cmd);
    if (cmd.startsWith("date +%s")) return { out: `${this.epoch}\n+0000\nUTC\n`, code: 0 };
    if (cmd.startsWith("logcat")) return { out: `${this.log.filter((l) => l.includes(C.sync_log)).at(-1) ?? ""}\n`, code: 0 };
    if (cmd.includes(C.unshare)) return this.script(cmd);
    // anything else that touches DJI's directory or the lock files writes them for real
    if (cmd.includes(C.config_dir)) this.djiWrites++;
    if (cmd.includes(" config ")) {
      if (this.configFails) return { out: "duss_shell: cannot open\n", code: 1 };
      this.conf = "temporary";
      this.djiWrites++;
      return { out: "", code: 0 };
    }
    if (cmd.includes(" msg_send ")) return this.send(/data=0x([0-9a-f]+)/.exec(cmd)![1]);
    if (cmd.includes("dji_mb_ctrl_")) {
      this.flock = false;
      this.otherFlocks = [];
      return { out: "", code: 0 };
    }
    return { out: "", code: 127 };
  }
  async push(): Promise<void> {}
  async pull(): Promise<Uint8Array> { return new Uint8Array(); }
}
