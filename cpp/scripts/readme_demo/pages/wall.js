// The wallpaper every page shares.
document.body.insertAdjacentHTML("afterbegin", `
<svg class="wall" viewBox="0 0 800 520" preserveAspectRatio="none" xmlns="http://www.w3.org/2000/svg">
  <defs>
    <linearGradient id="bg" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#0a2f8f"/><stop offset=".55" stop-color="#1557d6"/><stop offset="1" stop-color="#0fa3c4"/></linearGradient>
    <linearGradient id="r1" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stop-color="#2f7bff"/><stop offset="1" stop-color="#35e0d2"/></linearGradient>
    <linearGradient id="r2" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#6aa8ff"/><stop offset="1" stop-color="#1b4fd8"/></linearGradient>
    <linearGradient id="r3" x1="0" y1="1" x2="1" y2="0"><stop offset="0" stop-color="#7b5cff"/><stop offset="1" stop-color="#3fb6ff"/></linearGradient>
    <linearGradient id="r4" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#9af3e6"/><stop offset="1" stop-color="#2aa9e8"/></linearGradient>
  </defs>
  <rect width="800" height="520" fill="url(#bg)"/>
  <path d="M-40,150 C120,40 300,60 430,170 S700,330 860,210 L860,-40 L-40,-40 Z" fill="url(#r3)" opacity=".55"/>
  <path d="M-40,330 C90,210 250,230 380,320 S640,470 860,330 L860,560 L-40,560 Z" fill="url(#r2)" opacity=".8"/>
  <path d="M-40,400 C140,300 300,330 450,400 S700,500 860,400 L860,560 L-40,560 Z" fill="url(#r1)" opacity=".85"/>
  <path d="M-40,470 C160,400 330,430 480,470 S720,530 860,470 L860,560 L-40,560 Z" fill="url(#r4)" opacity=".9"/>
  <path d="M560,-40 C640,80 760,110 860,60 L860,-40 Z" fill="url(#r4)" opacity=".5"/>
</svg>`);
const CONTROLS = `<svg viewBox="0 0 84 14" fill="none" stroke="#5b6170" stroke-width="1.3"><path d="M2 7.5h12"/><rect x="36.5" y="2" width="11" height="11" rx="1.5"/><path d="M71 2l11 11M82 2l-11 11"/></svg>`;
for (const bar of document.querySelectorAll(".bar[data-controls]")) bar.insertAdjacentHTML("beforeend", CONTROLS);
