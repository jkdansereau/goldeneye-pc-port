---
title: GoldenEye 007 PC Port
# Description kept short (Bing's 160-character limit).
description: >-
  A native PC port of GoldenEye 007 (Nintendo 64, 1997), built from
  the decompiled source. v0.7.0 for Windows, Linux, Steam Deck and
  macOS (experimental).
# Freshness signals for jekyll-seo-tag (article:published_time / modified_time
# and the WebPage JSON-LD dates). Keep these equal to the last real content
# change of THIS page, not to the last release.
date: '2026-10-05'
modified_time: '2026-11-28'
locale: en_US
# The masthead is this page's title, so its first content h2 must NOT get the
# amber page-title look (double header). See the .flat-title rule in
# _includes/head-custom.html.
flat_title: true
---

A native PC port of _GoldenEye 007_ (Rare, 1997, Nintendo 64) for Windows,
Linux, Steam Deck and macOS. The original game code, reconstructed by the
[GoldenEye 007 decompilation](https://github.com/n64decomp/007), is compiled
for the host platform; no emulator is involved. This is the N64 game, distinct
from the later Xbox 360 remaster.

[Status](#status) · [Download](#download) · [See it running](#see-it-running) · [Known issues](#known-issues) · [Documentation](#documentation)

## Status

<div class="cblock" markdown="1">

### v0.7.0 (2026-11-27)
- **All three regions in every download** (US, PAL, Japanese). The game starts
  the build matching the ROM in `data/`. US is supported; PAL and Japanese are
  experimental.
- **Drop-in mods and HD texture packs**, opt-in and experimental. The community
  campaign mods *Goldfinger 64* and *Tomorrow Never Dies 64* are tested.
- **Xbox 360 HD layer** (experimental): HD levels, props, weapons and
  characters read from your own copy of the Xbox 360 release.
- **Restored multiplayer content**, off by default: the cut Statue Park and
  Cradle maps and the extended character roster.
- **Smoother 120 Hz+ presentation:** the crosshair and first-person weapon are
  now interpolated between game ticks, and frame pacing holds its lock to the
  display.
- **Gyro aim** on controllers with a motion sensor.
- **Audio on Linux** fixed for PulseAudio and ALSA systems.
- **Clear ROM errors:** a missing or incorrect ROM now names the expected file.
- Tested before publishing on Windows, an Apple Silicon Mac, a 2011 Linux
  laptop and a Steam Deck.
</div>

v0.7.0 includes everything from v0.6.0, which was built and tested but never
published. The project is pre-1.0: expect new features and occasional
changes between versions. The
[roadmap](https://github.com/jkdansereau/goldeneye-pc-port#status-and-roadmap)
lists what comes next.

<details id="known-issues">
<summary>Known issues</summary>

<p>The full list is in the <a href="https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/ROADMAP.md#known-issues">roadmap's known-issues table</a>.</p>

<ul>
<li><strong>PAL and Japanese builds are experimental.</strong> They pass the build checks on Windows, Linux and macOS but have not had the full playtest the US build receives.</li>
<li><strong>Mods, texture packs and the Xbox 360 HD layer are experimental</strong>, and the mod format may change.</li>
<li><strong>macOS is experimental and not notarized.</strong> Run <code>xattr -dr com.apple.quarantine &lt;folder&gt;</code> before the first launch.</li>
<li><strong>Windows: a game folder whose path contains characters outside plain ASCII</strong> makes the one-time first-launch conversion fail. Unpack into a plain-ASCII path.</li>
<li><strong>Split-screen with a keyboard and mouse plus a single controller</strong> stops at the multiplayer character select. Use two controllers for split-screen.</li>
<li><strong>Steam Deck at 90 fps:</strong> frame drops in the Bunker 1 and 2 firefights. Set the frame cap to 60 for those levels.</li>
<li><strong>Changing the aspect ratio inside a level</strong> can briefly glitch the weapon model. Change it from the front-end options instead.</li>
<li><strong>Saves from v0.4.0 and earlier</strong> may contain unlocks from <em>All unlocked</em>. Keep a backup of <code>data/ge007.eep</code>.</li>
</ul>

</details>

<details>
<summary>Release history</summary>

<p class="warn"><strong>Use the latest release.</strong> Older builds are listed for reference only.</p>

<ul>
<li><strong>2026-11-27 — v0.7.0</strong>: all three regions in every download, drop-in mods and HD texture packs, smoother 120 fps, gyro aim, Linux audio fix.</li>
<li><strong>2026-10-14 — v0.6.0</strong>: high frame rates up to 240 fps, experimental macOS on Apple Silicon, original control styles as an N64 controller. Built and tested, never published; included in v0.7.0. <a href="https://github.com/jkdansereau/goldeneye-pc-port/releases/tag/v0.6.0">Tag</a>.</li>
<li><strong>2026-10-07 — v0.5.0</strong>: split-screen multiplayer, a unified options menu, fog and fidelity fixes, emulator save import. <a href="https://github.com/jkdansereau/goldeneye-pc-port/releases/tag/v0.5.0">Release notes</a>.</li>
<li><strong>2026-09-28 — v0.4.0</strong>: native widescreen, mouse and controller aim, key rebinding, crosshair options, rumble, a rebuilt options overlay. <a href="https://github.com/jkdansereau/goldeneye-pc-port/releases/tag/v0.4.0">Release notes</a>.</li>
<li><strong>2026-09-20 — v0.3.0</strong>: the complete campaign playable at 60 fps on Windows, Linux and Steam Deck. <a href="https://github.com/jkdansereau/goldeneye-pc-port/releases/tag/v0.3.0">Release notes</a>.</li>
<li><strong>2026-09-04 to 2026-09-16 — v0.1.0 to v0.2.2</strong>: alpha and beta releases covering the build chain, software RSP, front end and per-level stabilization.</li>
</ul>

</details>

## Download

<div class="cblock" markdown="1">

| Platform | Download | Notes |
|---|---|---|
| **Windows** (x86-64) | [win64.zip](https://github.com/jkdansereau/goldeneye-pc-port/releases/latest) | Windows 10/11. Runtime libraries included. |
| **Linux** (x86-64) / **Steam Deck** | [linux tarball](https://github.com/jkdansereau/goldeneye-pc-port/releases/latest) | glibc 2.29+. SDL2 included. |
| **macOS** (Apple Silicon, experimental) | [macos-arm64 tarball](https://github.com/jkdansereau/goldeneye-pc-port/releases/latest) | macOS 14+. Not notarized; see the [macOS setup](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/user-guide.md#macos-apple-silicon-experimental). |

Every download contains the US, PAL and Japanese builds and the asset
conversion tool. **No ROM or game assets are included.** Place your own
GoldenEye 007 ROM in `data/` (see the
[ROM table](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/user-guide.md#whats-a-rom) for file names and SHA-1 hashes) and
start the game; the first launch converts the assets automatically. Full
steps are in the
[Quick start](https://github.com/jkdansereau/goldeneye-pc-port#quick-start).

The binaries are not code-signed. Each file carries a GitHub build-provenance
attestation: `gh attestation verify <file> --repo jkdansereau/goldeneye-pc-port`.

</div>

[Security status](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/security.md) covers what a release installs, and
[Fidelity status](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/fidelity.md) covers how closely it tracks the N64 game.

## See it running

<p class="clip"><img src="media/goldeneye-gh-preview.gif" alt="GoldenEye 007 running natively on PC: Dam and Facility in widescreen, the Runway intro dissolving from the Original N64 preset to max settings with the HD texture pack to the Xbox 360 HD layer, Xbox 360 HD gameplay, and two community campaign mods"></p>

Stills, captured in-engine. The [modding guide](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/modding.md) has footage of mod import, the campaign mods and the Xbox 360 HD layer.

<div class="viewer" id="viewer">
  <div class="vbar">
    <span class="dots"><i></i><i></i><i></i></span>
    <span class="lbl">viewer &mdash; in-engine captures, 3840&times;2160</span>
    <span class="idx" id="vIdx">1 / 29</span>
  </div>
  <div class="vstage">
    <img id="vImg" src="img/shots/compare-runway.jpg" alt="GoldenEye 007 PC port — Runway in four modes: Original N64, port default, HD texture pack, Xbox 360 HD layer">
    <button class="vbtn prev" id="vPrev" aria-label="previous capture">&#8249;</button>
    <button class="vbtn next" id="vNext" aria-label="next capture">&#8250;</button>
  </div>
  <div class="vcap"><span id="vCap">Runway in four modes: Original N64, port default, HD texture pack, Xbox 360 HD layer &mdash; v0.7.0</span></div>
</div>

## Contributing

- **Bug reports:** [open an issue](https://github.com/jkdansereau/goldeneye-pc-port/issues)
  with your platform, GPU and the steps to reproduce.
- **Source:** the game logic in `src/` is the decompilation; all hardware
  support is in the MIT-licensed `port/` layer.
  [Internals](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/internals.md) describes the architecture, and
  [Porting notes](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/porting-notes.md) catalogues the N64-to-PC bug classes
  encountered along the way.
- **Code:** the port layer, build system and `tools_pc/` are MIT-licensed.
  [CONTRIBUTING](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/CONTRIBUTING.md)
  explains the rules that keep the port faithful to the original game.
- **AI disclosure:** the port was developed with AI coding agents (Claude Code
  and a locally hosted open-weight model) under a single maintainer. The
  [development write-up](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/dev/agentic-development.md) documents the setup,
  timeline and workflow, including what did not work.

## How it works

The game code's logic and control flow come from the decompilation and are
kept unchanged. The few changes inside `src/` are gated behind `#ifdef PORT`:
mechanical 32-to-64-bit pointer-width fixes, a small number of approved timing
fixes, and opt-in features such as *All unlocked* and *Skip intro*.

The N64's Reality Signal Processor (RSP), the coprocessor that processes each
frame's display list, is reimplemented in software. The port interprets the
graphics commands (GBI) the game emits and translates them to OpenGL,
bypassing the RDP entirely. Video, audio, input, timers and save storage are
handled by a small dedicated layer that follows the architecture of the
[Perfect Dark PC port](https://github.com/perfect-dark-pc-port/perfect_dark), which runs
on the same Rare engine. See [Internals](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/internals.md) for details.

## Documentation

- [User guide](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/user-guide.md): settings, files, updating and troubleshooting
- [Modding guide](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/modding.md): mods, texture packs and the Xbox 360 HD layer
- [Building from source](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/building.md)
- [Internals](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/internals.md) and [porting notes](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/porting-notes.md): architecture and the N64-to-PC bug catalogue
- [Roadmap and known issues](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/ROADMAP.md)

<script>
  // console-viewer carousel: one media slot, cycle the captures. Vanilla JS.
  (function () {
    var slides = [
      { src:"img/shots/compare-runway.jpg", cap:"Runway in four modes: Original N64, port default, HD texture pack, Xbox 360 HD layer — v0.7.0" },
      { src:"img/shots/compare-airfield.jpg", cap:"Runway airfield in four modes — v0.7.0" },
      { src:"img/shots/compare-dam.jpg", cap:"Dam start in four modes — v0.7.0" },
      { src:"img/shots/feature-splitscreen.jpg", cap:"2-player split-screen — v0.5.0" },
      { src:"img/shots/feature-options.jpg", cap:"PC options menu, custom crosshair color — v0.5.0" },
      { src:"img/shots/mod-gf64-hotel.jpg", cap:"Goldfinger 64, a community campaign mod — v0.7.0" },
      { src:"img/shots/mod-gf64-pool.jpg", cap:"Goldfinger 64, one of its own characters — v0.7.0" },
      { src:"img/shots/mod-tnd64-bazaar.jpg", cap:"Tomorrow Never Dies 64, a community campaign mod — v0.7.0" },
      { src:"img/shots/mod-tnd64-party.jpg", cap:"Tomorrow Never Dies 64, launch party — v0.7.0" },
      { src:"img/shots/xbla-dam-wide.jpg", cap:"Dam — Xbox 360 HD layer, intro attract, 4K — v0.7.0" },
      { src:"img/shots/xbla-runway-wide.jpg", cap:"Runway — Xbox 360 HD layer, intro attract, 4K — v0.7.0" },
      { src:"img/shots/xbla-jungle-crash.jpg", cap:"Jungle — Xbox 360 HD layer with HD characters, 4K — v0.7.0" },
      { src:"img/shots/xbla-cradle-tower.jpg", cap:"Cradle — Xbox 360 HD layer with HD characters, 4K — v0.7.0" },
      { src:"img/shots/xbla-dam-tower.jpg", cap:"Dam guard tower — Xbox 360 HD layer, 4K — v0.7.0" },
      { src:"img/shots/xbla-runway-airfield.jpg", cap:"Runway airfield — Xbox 360 HD layer, intro attract, 4K — v0.7.0" },
      { src:"img/shots/xbla-jungle-light.jpg", cap:"Jungle — Xbox 360 HD layer, intro attract, 4K — v0.7.0" },
      { src:"img/shots/xbla-cradle-dish.jpg", cap:"Cradle antenna — Xbox 360 HD layer, intro attract, 4K — v0.7.0" },
      { src:"img/shots/shot-01.jpg", cap:"Dam — v0.5.0 intro attract, 4K" },
      { src:"img/shots/shot-03.jpg", cap:"Runway — v0.5.0 intro attract, 4K" },
      { src:"img/shots/shot-04.jpg", cap:"Surface — v0.5.0 intro attract, 4K" },
      { src:"img/shots/shot-09.jpg", cap:"Frigate — v0.5.0 intro attract, 4K" },
      { src:"img/shots/shot-11.jpg", cap:"Surface 2 — v0.5.0 intro attract, 4K" },
      { src:"img/shots/shot-16.jpg", cap:"Statue — v0.5.0 intro attract, 4K" },
      { src:"img/shots/shot-20.jpg", cap:"Archives — v0.5.0 intro attract, 4K" },
      { src:"img/shots/shot-21.jpg", cap:"Cradle — v0.5.0 intro attract, 4K" },
      { src:"img/shots/shot-24.jpg", cap:"Aztec — v0.5.0 intro attract, 4K" },
      { src:"img/shots/shot-27.jpg", cap:"Control — v0.5.0 intro attract, 4K" },
      { src:"img/shots/shot-28.jpg", cap:"Streets — v0.5.0 intro attract, 4K" },
      { src:"img/shots/shot-29.jpg", cap:"Jungle — v0.5.0 intro attract, 4K" }
    ];
    var img = document.getElementById("vImg"),
        cap = document.getElementById("vCap"),
        idx = document.getElementById("vIdx"),
        i = 0;
    function show(n) {
      i = (n + slides.length) % slides.length;
      img.src = slides[i].src;
      img.alt = "GoldenEye 007 PC port — " + slides[i].cap +
                ", in-engine capture, 3840×2160";
      cap.textContent = slides[i].cap;
      idx.textContent = (i + 1) + " / " + slides.length;
    }
    document.getElementById("vPrev").addEventListener("click", function () { show(i - 1); });
    document.getElementById("vNext").addEventListener("click", function () { show(i + 1); });
    document.addEventListener("keydown", function (e) {
      if (e.key === "ArrowLeft") show(i - 1);
      else if (e.key === "ArrowRight") show(i + 1);
    });
    show(0);
  })();
</script>

<script type="application/ld+json">
{
  "@context": "https://schema.org",
  "@type": "Software",
  "name": "GoldenEye 007 PC Port",
  "genericName": "Native PC port of a Nintendo 64 game",
  "softwareName": "GoldenEye 007 PC Port",
  "category": "GameCategory",
  "description": "A native PC build of GoldenEye 007 (Rare, 1997, Nintendo 64), compiled from the n64decomp/007 decompilation with the N64's RSP emulated in software. Ships no ROM and no game assets; you supply your own.",
  "softwareVersion": "0.7.0",
  "datePublished": "2026-10-05",
  "dateModified": "2026-11-27",
  "operatingSystem": ["Windows", "Linux", "Steam Deck", "macOS"],
  "downloadUrl": "https://github.com/jkdansereau/goldeneye-pc-port/releases",
  "distributionType": "Software-Offline",
  "officialDistribution": {
    "@type": "SoftwareDistribution",
    "downloadUrl": "https://github.com/jkdansereau/goldeneye-pc-port/releases",
    "distributionLicense": "MIT"
  },
  "license": "https://opensource.org/licenses/MIT",
  "isFreeApplication": true,
  "url": "https://jkdansereau.github.io/goldeneye-pc-port/",
  "sameAs": "https://github.com/jkdansereau/goldeneye-pc-port",
  "publisher": {
    "@type": "Person",
    "name": "jkdansereau",
    "url": "https://github.com/jkdansereau"
  },
  "gallery": [
    "https://jkdansereau.github.io/goldeneye-pc-port/img/shots/shot-28.jpg",
    "https://jkdansereau.github.io/goldeneye-pc-port/img/shots/shot-01.jpg",
    "https://jkdansereau.github.io/goldeneye-pc-port/img/shots/shot-24.jpg"
  ],
  "alternateName": "GoldenEye 007 (Nintendo 64, 1997) on the PC"
}
</script>
