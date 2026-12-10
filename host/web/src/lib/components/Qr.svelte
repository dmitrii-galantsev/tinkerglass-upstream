<script lang="ts">
  // A QR code of an address, for a phone that cannot see the page's remembered addresses. Encodes
  // with uqr (MIT) and draws the modules as one SVG path: no image, no network, no canvas.
  import { encode } from "uqr";

  interface Props {
    text: string;
    /** the drawn size in px */
    size?: number;
    /** what the code says, for a screen reader */
    label?: string;
  }
  let { text, size = 132, label = text }: Props = $props();

  const BORDER = 2;
  const qr = $derived(encode(text, { ecc: "M", border: BORDER }));
  const path = $derived.by(() => {
    let d = "";
    qr.data.forEach((row, y) => row.forEach((dark, x) => {
      if (dark) d += `M${x} ${y}h1v1h-1z`;
    }));
    return d;
  });
  // uqr's data already carries the border
  const view = $derived(qr.size);
</script>

<svg class="qr" width={size} height={size} viewBox="0 0 {view} {view}" role="img" aria-label={label}
  shape-rendering="crispEdges">
  <rect width={view} height={view} fill="#fff" />
  <path d={path} fill="#000" />
</svg>

<style>
  .qr { display: block; border-radius: 6px; }
</style>
