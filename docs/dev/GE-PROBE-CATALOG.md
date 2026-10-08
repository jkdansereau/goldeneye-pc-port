# GE_ diagnostic-probe catalog (keep vs strip before a `main` merge)

The `macos` track added a set of env-gated, diagnostic-only `GE_` probes to
triage the D589/D591/D592 wide-pixel + GL-layer work. All of them are **off
by default** (a `getenv` returns NULL → no code runs) and **change no game
behavior** when unset. The decision owed before any merge toward `main`
(§4, post-1.0) is, per probe: **keep** (a useful shipping debug tool) or
**strip** (diagnostic-only, no shipping value, or a `src/game` edit that is
not a port-layer fix). This file is that catalog — the tracker row is ROADMAP
§7 "GE_ probe catalog."

## The macOS-track texture / ABI probes

| Probe | Where | Gate | What it does | Disposition |
|---|---|---|---|---|
| `GE_TEXDUMP` | `port/fast3d/gfx_pc.cpp` (import) + `port/fast3d/gfx_opengl.cpp` (GL upload) | master, cached `getenv` | Per-import `GE_TEXI`/`GE_TEXN` log lines; `texdump/rNNN_*` normalized bins; GL-level `tNNN_*.ppm` + `.rgba32` (the exact `glTexImage2D` input, D592 Q1). Zero hot-loop cost when unset (the `getenv` is cached once). | **KEEP** — the standing cross-platform texture-triage tool (predates the macOS track; B2/D161). |
| `GE_TEXDUMPROW` | `port/fast3d/gfx_pc.cpp` | sub-gate (needs `GE_TEXDUMP`) | Dumps the FINAL post-transform source bytes keyed by the stable RAW source address (`texdump/row_<rawaddr>_f<fmt>_s<siz>.bin`) — the D592 cross-platform byte-compare key. | **KEEP** — cheap, off by default, and the raw-addr key is the right way to compare a specific texture across platforms (the positional rNNN index is not a stable key). |
| `GE_TEXRAW` | `port/fast3d/gfx_pc.cpp` | sub-gate (needs `GE_TEXDUMP`) | Writes the RAW source bytes handed to the importer (`texdump/rNNN_*.bin`). | **KEEP** — part of the same triage family. |
| `GE_TEXP` | **`src/game/image.c`** | independent `getenv` | D589 L2: logs pool-cursor state after each pool load. | **STRIP before main** — it is a **`src/game` edit** (not a port-layer fix) with no shipping value; the pool-cursor dump served the D589 L2 cross-check only. Removing it returns `image.c` to the N64 build. |
| `GE_SIZEOF` | `port/src/main.c` | `#ifdef PORT` + `getenv` | Startup ABI-width canary (`sizeof` of key structs/pointers) for a quick 32/64-bit sanity check on a fresh platform. | **STRIP before main** — one-off diagnostic; the ongoing ABI-width regression check is the `tools_pc/abi_ratchet.py` CI ratchet, so the runtime dump is redundant. (If we want a permanent per-platform canary, keep it — but the default call is to strip.) |
| `GE_NPOT_NOGENMIP` | `port/fast3d/gfx_opengl.cpp` | `#ifdef PORT` + `getenv`, default off | **The D592 fix** (not a probe): skip `glGenerateMipmap` for NPOT textures so the Metal backend doesn't build a bad mip chain (the rock striping). N64-faithful (the RDP only mip-mapped POT); x86_64 unaffected by default. | **KEEP** — it is a shipping driver-compat fix, gated so it can be A/B'd and disabled. |
| `GE_TEXSTATE` | `port/fast3d/gfx_opengl.cpp` (upload + set_sampler) | `#ifdef PORT` + `getenv`, default off, needs `--debug-gl` (logs at `LOG_NOTE`) | D592 Q2: logs the **effective sampler state** for the bound texture — the *set* min/mag filter, mip level count, aniso level + mode, the aniso extension availability, and per-NPOT-shape mip level counts (`TEXSTATE sam` / `TEXSTATE up` lines), deduped so it prints once per distinct config. | **STRIP before main** — one-off D592 GL-state diagnostic; no shipping value. The `set(...)` fields are the authoritative sampler state; the `q(...)` GL-query fields were unreliable on Win (returned 0). |

## Notes
- **Stripping is a mechanical, behavior-neutral edit**: delete the `getenv`
  + the env-gated block; nothing else references the probe (each is self-
  contained). `GE_TEXP` and `GE_SIZEOF` are the only two with a real
  "should not ship" character; the `GE_TEXDUMP` family is the kind of
  triage tool that earns its place in the tree.
- The broader `GE_` set (the ~70 vars in `port/`: `GE_QUITFRAME`, `GE_PCDUMP`,
  `GE_RSEED`, `GE_DETERM`, the `GE_OPTIONSOVERLAY_*` UI probes, the `GE_ZF*`
  z-fog family, etc.) is the standing debug-tool set and is **out of scope**
  for this decision — it already ships. Only the **macOS-track additions**
  above need a keep/strip verdict.
- **Ordering:** strip (or consciously keep) `GE_TEXP` + `GE_SIZEOF` as part of
  the §4 post-1.0 macOS merge, *before* the branch goes near `main`; leave the
  `GE_TEXDUMP` family and `GE_NPOT_NOGENMIP` in.
