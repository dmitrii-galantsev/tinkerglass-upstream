import clockContract from "../../../contract/clock.json" with { type: "json" };
import type { Device, ShellResult } from "../src/device.ts";

const C = clockContract.clock;
export const utc = (y: number, mo: number, d: number, h: number, mi: number, s: number) => Date.UTC(y, mo - 1, d, h, mi, s) / 1000;

export const OK_OUT = "failed count: 0/1\nresp_len 1\nresp_data: 00\n";

/** A goggles whose shell understands the commands setClock sends. */
export class ClockGoggles implements Device {
  readonly label = "fake";
  readonly commands: string[] = [];
  epoch = utc(2026, 9, 20, 12, 0, 0);
  /** the config duss_shell reads; null: none */
  conf: string | null = null;
  saved: string | null = null;
  flocks = 0;
  log: string[] = ["01-01 00:00:01.000 I/X: unrelated", "09-20 12:00:00.000 I/TIME_SYNC: TIME_SYNC: sync time to GFSK success"];
  configFails = false;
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

  async sh(cmd: string): Promise<ShellResult> {
    this.commands.push(cmd);
    if (cmd.startsWith("date +%s")) return { out: `${this.epoch}\n+0000\nUTC\n`, code: 0 };
    if (cmd.startsWith("logcat")) return { out: `${this.log.filter((l) => l.includes(C.sync_log)).at(-1) ?? ""}\n`, code: 0 };
    if (cmd.startsWith("if [ -e") && cmd.includes(" cp -p ")) {
      if (this.conf !== null) this.saved = this.conf;
      return { out: "", code: 0 };
    }
    if (cmd.includes(" config ")) {
      if (this.configFails) return { out: "duss_shell: cannot open\n", code: 1 };
      this.conf = "temporary";
      this.flocks++;
      return { out: "", code: 0 };
    }
    if (cmd.includes(" msg_send ")) {
      this.sent = /data=0x([0-9a-f]+)/.exec(cmd)![1];
      this.flocks++;
      if (this.sendOut === OK_OUT && this.writesRtc) {
        this.log.push(`12-19 12:00:00.${this.log.length} I/TIME_SYNC: ${C.sync_log}`);
        this.epoch = this.decode(this.sent);
      }
      return { out: this.sendOut, code: this.sendCode };
    }
    if (cmd.startsWith("rm -f")) {
      this.conf = null;
      this.flocks = 0;
      if (this.saved !== null) { this.conf = this.saved; this.saved = null; }
      return { out: "", code: 0 };
    }
    return { out: "", code: 127 };
  }
  async push(): Promise<void> {}
  async pull(): Promise<Uint8Array> { return new Uint8Array(); }
}

const target = utc(2026, 12, 19, 12, 0, 0);
const fast = { confirmPollMs: 1, confirmS: 0.05 };

