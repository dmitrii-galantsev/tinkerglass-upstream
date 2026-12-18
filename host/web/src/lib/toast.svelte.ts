// Small, unobtrusive status toasts: a saved setting, or why it failed. Auto-hiding.
export type ToastTone = "ok" | "bad";
export interface Toast {
  id: number;
  text: string;
  tone: ToastTone;
  key?: string;
}

class Toasts {
  items = $state<Toast[]>([]);
  private seq = 0;
  private timers = new Map<number, ReturnType<typeof setTimeout>>();

  show(text: string, tone: ToastTone = "ok", key?: string, ms = 2600) {
    const previous = this.items.find((t) => t.key === key && key !== undefined);
    if (previous) this.dismiss(previous.id);
    const kept = this.items.slice(-2);
    for (const t of this.items) if (!kept.includes(t)) this.clearTimer(t.id);
    const id = ++this.seq;
    this.items = [...kept, { id, text, tone, ...(key !== undefined ? { key } : {}) }];
    this.timers.set(id, setTimeout(() => this.dismiss(id), tone === "bad" ? Math.max(ms, 5000) : ms));
  }

  private clearTimer(id: number) {
    const timer = this.timers.get(id);
    if (timer !== undefined) { clearTimeout(timer); this.timers.delete(id); }
  }

  dismiss(id: number) {
    this.clearTimer(id);
    this.items = this.items.filter((t) => t.id !== id);
  }
}

export const toasts = new Toasts();
