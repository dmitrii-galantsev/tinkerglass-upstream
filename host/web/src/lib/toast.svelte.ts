// Small, unobtrusive status toasts: a saved setting, or why it failed. Auto-hiding.
export type ToastTone = "ok" | "bad";
export interface Toast {
  id: number;
  text: string;
  tone: ToastTone;
}

class Toasts {
  items = $state<Toast[]>([]);
  private seq = 0;
  private timers = new Map<number, ReturnType<typeof setTimeout>>();

  show(text: string, tone: ToastTone = "ok", ms = 2600) {
    const id = ++this.seq;
    this.items = [...this.items.slice(-2), { id, text, tone }];
    this.timers.set(id, setTimeout(() => this.dismiss(id), tone === "bad" ? Math.max(ms, 5000) : ms));
  }

  dismiss(id: number) {
    const timer = this.timers.get(id);
    if (timer !== undefined) { clearTimeout(timer); this.timers.delete(id); }
    this.items = this.items.filter((t) => t.id !== id);
  }
}

export const toasts = new Toasts();
