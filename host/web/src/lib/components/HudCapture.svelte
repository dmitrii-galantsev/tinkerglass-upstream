<script lang="ts">
  // The owner's own capture of the Fox Hunt HUD on the goggles (960 x 540), with numbered pins.
  import { asset } from "$app/paths";

  const pins: [number, number][] = [[7, 11], [11, 63], [24.5, 72], [50, 78], [79, 62], [67.5, 13]];
  const legend: [string, string][] = [
    ["Channel", "band and MHz, receive width"], ["Level per antenna", "1 to 4, dBm"], ["Polarisation ring", "from the antenna spread"],
    ["Phase strip", "bearing from phase"], ["Bearing radar", "with head attitude"], ["Link quality", "of the hunted signal"],
  ];
</script>

<div class="hud">
  <img src={asset("img/foxhunt-hud.png")} width="960" height="540" loading="lazy"
    alt="Fox Hunt HUD captured on the goggles: channel badge, four antenna level bars, polarisation ring, Phase strip and bearing radar, held on a frame with no signal" />
  {#each pins as [x, y], i (i)}<span class="pin" style:left="{x}%" style:top="{y}%" aria-hidden="true">{i + 1}</span>{/each}
</div>
<ol class="legend">
  {#each legend as [a, b], i (a)}<li><b aria-hidden="true">{i + 1}</b><span class="hi">{a}</span> <span class="muted">{b}</span></li>{/each}
</ol>
<div class="cells" aria-label="Measured on tinkerglass-a431, 12-16">
  <div><span>HUD rate</span><b>29.96<small>fps</small></b></div>
  <div><span>camera</span><b>59.94<small>fps</small></b></div>
  <div><span>draw, host</span><b>1.5<small>ms mean</small></b></div>
  <div><span>draw p95</span><b>1.9<small>ms</small></b></div>
</div>
<p class="pf">Measured on a431, 12-16, bench, nobody wearing the goggles.</p>

<style>
  .hud { position: relative; background: #05080a; aspect-ratio: 16 / 9; overflow: hidden; }
  .hud img { display: block; width: 100%; height: 100%; }
  .pin { position: absolute; transform: translate(-50%, -50%); width: 19px; height: 19px; border-radius: 50%; background: var(--acc); color: var(--accent-ink); font: 700 11px/19px var(--f-mono); text-align: center; }
  .legend { list-style: none; margin: 0; display: grid; grid-template-columns: repeat(auto-fill, minmax(190px, 1fr)); gap: 4px 14px; padding: 9px 12px; font-size: var(--f-s); }
  .legend b { display: inline-block; width: 17px; height: 17px; border-radius: 50%; background: var(--acc); color: var(--accent-ink); font: 700 10px/17px var(--f-mono); text-align: center; margin-right: 6px; }
  @media (max-width: 760px) { .pin { width: 15px; height: 15px; font-size: 9px; line-height: 15px; } }
</style>
