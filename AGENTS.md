# AGENTS.md — GoldenEye 007 PC Port

## What this is

- `n64decomp/007`: WIP decompilation of GoldenEye 007 (N64), byte-matches US/EU/JP ROMs.
- Active work: **PC port** modelled on the Perfect Dark PC port (same Rare "Indy" engine family).
- **Reference docs:** `docs/internals.md` — architecture, GE-specific RSP deltas, phased plan (§1–§10). `docs/dev/findings.md` — the `Dxx` finding log (§F + §H). **Look up findings via `docs/dev/findings-index.csv` (label, one-liner, status; regenerate with `tools_pc/gen_findings_index.py`), then read only the specific `## Dxx` entry (multi-pass labels like D202/D176(a) have large sections — grep within the section or read with offset/limit, don't slurp it whole). Never linear-read.** The other two mega-docs have the same treatment: `docs/ROADMAP.md` rows via `docs/dev/roadmap-index.csv` and `docs/porting-notes.md` entries via `docs/dev/porting-notes-index.csv` (label/section, one-liner, status; regenerate both with `tools_pc/gen_tracker_indexes.py`, staleness check with `--check`) — grep the CSV, then read only the matching row/entry. `docs/porting-notes.md` — the recurring N64→PC bug classes (dense; skim the headers, read what's relevant).
- **Open work / known issues:** `docs/ROADMAP.md` — the single tracker; add new items there, never start a new backlog/roadmap file.
- **Current status:** the README "Status" section (`docs/dev/LEVEL-STATUS.md` is a historical per-level sweep record). Current task + environment: `docs/HANDOFF.md` (a rolling local working file — may be absent in a fresh clone; fall back to the README "Status" section).
- **Dispatching subagents?** `docs/dev-process.md` — task budgets/deadlines, file partitioning, pre-flight, the standard brief template. Every investigation subagent reads `docs/porting-notes.md` first and appends to it.

## Public site (`docs/index.md`) — presentation layer, not a source of truth

GitHub Pages publishes a **single landing page**, `docs/index.md` (plus the
themed `docs/404.html` and the images under `docs/img/` and `docs/media/`);
everything else under `docs/` is excluded in `docs/_config.yml` and is linked
from the landing page by its GitHub URL (decided 2026-11-26, following the
README-first layout of the reference ports such as Ship of Harkinian and
Zelda 64: Recompiled). Local preview: `node scratch/build_preview.mjs`.

- **The landing page summarises** the README, ROADMAP and release notes and
  may go stale. Do not consult it as work information or treat a mismatch
  with `docs/ROADMAP.md` or the finding log as a bug. Update it only when the
  task says so, sourcing every fact from the ROADMAP / README / finding log.
- **A new top-level `.md` under `docs/` is published unless added to the
  `exclude:` list** in `docs/_config.yml` (`dev/` is excluded as a whole).
- **Player and reference docs live in the repo:** `README.md`,
  `docs/user-guide.md`, `docs/modding.md`, `docs/about.md`, `docs/building.md`,
  `docs/security.md`, `docs/fidelity.md`, `docs/internals.md`,
  `docs/porting-notes.md`, `docs/dev-process.md`. Edit them normally.
- **Public text voice:** neutral, professional technical writing — no
  "I/we", no contractions, no finding labels or internal process terms in
  player-facing text (README, landing page, release notes, bundle README,
  user and modding guides). The repository is a public portfolio piece.

## Non-negotiables

1. **N64 build untouched.** `Makefile`, `tools/`, `rsp/`, `ld/` belong to the N64 build. Never modify them for the PC port.
2. **Game logic is unmodified.** The decomp's control flow and behavior are ground truth for 1:1 fidelity — never change them. All N64 *hardware* dependencies are satisfied by the `port/` layer; if a game file seems to need a behavioral change, stop and check the exception below before assuming the fix belongs in `port/`. **Diagnosis is never restricted — only the fix.** Trace a bug as deep into `src/game` state as the evidence leads, and name the exact struct/field/logic responsible, before deciding which of three buckets it falls in (full framing: `docs/dev-process.md`). **Narrow exception (ABI/layout only):** the 32→64-bit pointer-width transition forces a small class of mechanical, semantics-preserving edits that cannot be isolated in `port/` — **any struct-layout or pointer-width-driven misread caused by 32→64-bit widening**, whether in a ROM-serialized record (a struct with a 32-bit-pointer field misaligns when read as 64-bit) or a **live runtime struct/union** (a raw-byte offset alias into a union arm whose true field shifted because an earlier member in the same union widened — the D209/D210/D255 pattern; see `docs/porting-notes.md` §A1 for the full catalogue and its diagnostic tells). These follow the PD ground-truth pattern (store the embedded address as `u32` and cast to a real pointer at the use site; or read the correctly-named/typed field instead of a raw-offset/mistyped alias), change no logic or behavior, and are each documented in `docs/dev/findings.md` §F/D3x, cross-tagged to §A1 where that pattern applies. **A genuine behavioral difference** — the decomp's byte-identical code, given verified-correct inputs, still diverging from real N64 behavior — is not covered by this exception and requires the rule-2 sign-off procedure (`docs/dev-process.md`) before any `src/game` edit.  **Capacity-only exception (user-approved 2026-09-28, D413):** raising a compiled table/array/pool capacity (or making it a pointer to the unchanged ROM array) so a drop-in mod can exceed vanilla limits is permitted under `#ifdef PORT` when vanilla behavior is provably identical (same initial contents, same constants without a mod, e.g. `rommodTextureCap()`, `g_MaxProps`, `STAN_MAX_ROOMS`) and it is documented in `docs/dev/findings.md`. No control-flow change. No other game-code edits are permitted.
3. **Region macros mirror the Makefile.** `CMakeLists.txt` `REGION_DEFS` must match the N64 Makefile's per-region macro set exactly (finding A1). Divergence = silent branch divergence + link failures.
4. **`src/libultrare/Makefile.libultrare` is ground truth** for original-vs-Rare libultra files (finding B3). The PC build compiles: `libultra/audio`, `libultrare/audio` (drvrNew/env/reverb), `libultra/gu`, and `libultrare/io/vitbl.c` only. All other `io/` + `os/` files are excluded and shimmed in `port/src/libultra.c`.
5. **`rsp/graphics/gmain.s` is the RSP ground truth** — the authoritative reference for which GBI commands GE emits (modified fast3d, 1545 lines). We do not run it on PC; `port/fast3d/` replaces it. Use it to validate the software RSP's command decoding and the custom CC/RM modes.

## Tree hygiene & release gate

Standing rules for anything that lands in the tracked tree or in a push. These
exist because the repo is public, MIT-licensed, forked, and its history is
mostly agent-authored.

1. **No local machine paths.** Tracked files carry no local absolute paths and
   no usernames. Use the placeholder convention: `<repo>` = this working
   directory, `<repos>` = the local source-repos root, `<games>` / `<videos>` =
   local media roots, `<python>` = the local CPython install, `<temp>` = a
   writable native temp dir (legend at the top of
   `docs/dev/HANDOFF-ARCHIVE.md`). Tools must not default to a machine-specific
   path — take the path as an argument and error if it is missing.
2. **No contributor emails in prose.** Credit people by name plus the PR/issue
   that carries the change ("co-authored with X (#123)"), never an inline
   `<email>` trailer inside findings text or docs. Commit-trailer emails must
   be noreply forms, never a contributor's real address.
3. **Every vendored third-party component is declared in `NOTICE`** with its
   license and holder — the "Third-party code vendored into the port layer" and
   "Vendored build tooling" lists. GPL sources must ship their license text
   in-tree (`tools/gzipsrc/COPYING`). MIT covers only our original work; never
   relicense inherited code and never re-license the repo (forks depend on the
   MIT `LICENSE` staying put).
4. **Screenshots are game content.** A framebuffer capture is a derivative work
   of Nintendo/MGM art regardless of which engine drew it. Keep repo imagery
   documentary and small (bug shots, previews — downscaled), and never commit
   bulk ROM-derived captures: capture output dirs are gitignored
   (`tools_pc/sweep-captures/cap-*/`, `tools_pc/sweep-captures/**/*.ppm`); the
   only bulk imagery in the tree is `tools_pc/golden/**/*.png`
   (195 PNGs as of 2026-10-23: the 63-frame `win`/`linux`/`deck` sets nested per level at
   `tools_pc/golden/<level>/{win,linux,deck}/` plus the region-variant golden sets
   `tools_pc/golden/dam/{win-pal,win-jpn}/` added with D1129; the `deck` set added
   2026-10-05 with maintainer approval), which exists because `verify.sh`
   consumes it. Downloads ship no game content at all.
5. **Batch, don't spam.** Accumulate approved doc/tree fixes across a session
   into ONE commit; no per-item branches.
6. **Release gate.** Before pushing a release: the PII scrub and legal/copyright
   review reports (gitignored, `docs/dev/notes/`) must be run and clean, and the
   README Legal section must name every rights holder the game's trademarks
   implicate. Rewriting pushed history (squash) needs explicit maintainer
   consent, and any such report states the remote + branch it applies to.
   **Remote split (maintainer policy, ratified after the 2026-10-20
   accidental `git push origin main`):** all day-to-day pushes go to Forgejo
   (`forgejo`), the canonical live copy. GitHub (`origin`) is push-restricted:
   release content goes to a `release/` branch only — NEVER direct to
   `main` on GitHub. This clone additionally has origin's push URL disabled
   so any `origin` push fails locally; for a gate push restore it (`git
   remote set-url --push origin <github-url>`), push the `release/` branch
   only, then re-disable it. When rewinding an accidental GitHub push, the
   target is the last state GitHub actually had (`git reflog show
   origin/main`), not "the tip before this session" — the two differ when
   the local line is days ahead of the remote.
7. **Squashes and history rebuilds must not erase contributor PRs.** Release
   lines may squash *our own* work, but every contributor PR whose content
   shipped gets a zero-diff record merge at its timeline position (merge
   commit with the PR head as second parent, tree unchanged) so the PR shows
   as merged and the contributor's commits stay reachable in public history
   with their authorship. If the PR's base is a stale internal branch, merge
   it there via `gh pr merge` so the badge is true; GitHub refuses a base
   change to a branch that already contains the head. Superseded/reworked
   PRs are never merged — comment + let the author close. Before force-
   pushing a rewritten release branch: back up the pushed tip to Forgejo
   (`backup/<branch>-pre-rebuild-<date>`), pass a byte-identical tree-diff
   gate against the old tip, re-run CI, and note the rebuild in any open
   issue that tells people to build the branch.
8. **Commit authorship is the canonical maintainer identity only.** Commits
   land as `James Dansereau <106631954+jkdansereau@users.noreply.github.com>`
   (the noreply GitHub links to the maintainer account). Never commit under
   a machine/session identity (`james@...`, `maintainer@...`, local names):
   GitHub attributes commits by email to *any* account that owns it, so a
   stray identity can tag a stranger's profile as a contributor of this
   repo (the 2026-10-20 incident: `james@users.noreply.github.com` and
   `maintainer@users.noreply.github.com` appeared in the contributor graph
   from six of our own commits). Pre-push gate: `git shortlog -sne
   origin/main..HEAD` (or the release line's base) must show only the
   canonical identity plus known contributor emails (their PR record-merges
   carry *their* authorship, which is correct). The six 2026-10-07/11 stray
   commits mapped in `.mailmap` are the only known exception and vanish once
   the `release/v0.7.0` line is rebuilt with `filter-repo --mailmap` and
   origin's ref moves onto it. The `.mailmap` also normalizes local reads; 
   GitHub ignores it, so the gate is the only protection for the public graph.

## Critical files

| File | Role |
|---|---|
| `docs/internals.md` | Architecture + RSP deltas + phased plan (§1–§10). Reference, not a linear read. |
| `docs/dev/findings.md` | The `Dxx` finding log (§F/§H); lookups via `docs/dev/findings-index.csv`. |
| `CMakeLists.txt` | PC build (parallel to the N64 Makefile). Source list + `REGION_DEFS` live here. |
| `port/src/` | Shims: `libultra.c` (OS API; also shims the scheduler's hardware leaf calls and runs the software RSP inline — the game's real `src/sched.c` is compiled), `n64stubs.c` (boot/TLB/FPU/rmon), `random.c` (PRNG ported verbatim from `random.s`), `ucode.c` (microcode segment markers), `main.c`, `video.c`, … |
| `port/fast3d/` | Software RSP (adapted from the PD port). The main Phase 2 work. |
| `rsp/graphics/gmain.s` | GE's RSP ucode — ground truth for GBI/CC/RM. |
| `reference/mouse-injector/README.md` | **Stub only** — the vendored GEPD-Edition Mouse Injector source (GPLv2) was removed from the public repo 2026-09-19 (license hygiene: GPL code + prebuilt binary in an MIT project; it was never compiled here). The stub records provenance + how to re-vendor locally (gitignored). The ported mouse-aim model lives in `port/src/input.c` (D194 lineage); design record: `docs/dev/GEPD-INPUT-PLAN.md`. |
| A local **Perfect Dark PC port** checkout ([fgsfdsfgs/perfect_dark](https://github.com/fgsfdsfgs/perfect_dark)) | **Standing reference** — consult it whenever a work item has a PD analogue (same Rare engine family): port-layer ground truth (`port/fast3d/`, crash/system/video), plus copy candidates `port/src/preprocess/` (N64→PC asset conversion; `filemodel.c` is the D43 near-analogue) and `mixer.c`/`input.c`/`fs.c`. Port-layer files only; same family ≠ identical format — validate per field. Full audit: `docs/internals.md` §2.4. |
| A local **Dab's Perfect Dark mod** checkout (MIT; a fork of the PD PC port) | **Gold standard for extra features** (maintainer 2026-10-11): the PD port above stays the main lineage for the port layer; for features beyond the N64 -- mod system (`mods/<name>/{files,segs,textures}`), texture/model packs, XBLA content imports (its `gebean.c` parses the GoldenEye XBLA "Bean" CAFF build), QoL -- check its `CLAUDE-notes/*.md` design records and code first and follow its layout. Same family != identical format: validate per field; declare reused code in `NOTICE`. |

## Build

```sh
./build-pc.sh ntsc-final   # or pal-final / jpn-final
```

Needs CMake + SDL2 + zlib + OpenGL, and must run from the MSYS2 MINGW64 shell
(see `build-pc.sh` header and `docs/building.md`). ROM goes in `./data/`
(not distributed); assets must be extracted from it first (`docs/building.md`).

**Windows build failures — diagnose in this order** (full fix history:
`docs/building.md` → "Windows build environment"): unwritable native TMP at
the link step ("Cannot create temporary file in C:\Windows\") — `build-pc.sh`
self-heals via the PowerShell re-exec; a running `ge007*.exe` locking the
output file ("Permission denied" relink) — close the game, never kill the
user's process; missing `C:\msys64\mingw64\bin` on the calling PATH ("libmpfr-6.dll
cannot open"). **Stale-binary tell:** after any build, check the exe mtime and
that a current env probe string greps inside it — `build-pc.sh` output can
claim success while the exe was not rebuilt.

## Verification ritual (after any build-affecting change)

0. **Region syntax.** Before landing any change to `port/` or to a region-conditional struct/`#ifdef VERSION_*` code, syntax-check (`gcc -fsyntax-only`, with the normal include paths) under all three `REGION_DEFS` sets in `CMakeLists.txt`: `ntsc-final` (`-DVERSION_US -DLANG_US -DREFRESH_NTSC -DLEFTOVERDEBUG -DLEFTOVERSPECTRUM -DBUGFIX_R0 -DBYTEMATCH`), `pal-final` (`-DVERSION_EU -DLANG_EU -DREFRESH_PAL -DBUGFIX_R1 -DBUGFIX_R2 -DBYTEMATCH`), `jpn-final` (`-DVERSION_JP -DLANG_JP -DREFRESH_NTSC -DBUGFIX_R1 -DLEFTOVERDEBUG -DLEFTOVERSPECTRUM -DBYTEMATCH`). CI configures `ntsc-final` only, so PAL/JPN-only breakage (`docs/porting-notes.md` §D23 class; e.g. an unconditional write to a field absent in the `VERSION_EU` arm of a struct) ships silently.
1. **Undefined symbols.** Every symbol referenced by the compiled set (see `CMakeLists.txt`: `SRC_GAME`, `SRC_ENGINE`, `SRC_LIBAUDIO`, `SRC_LIBULTRARE_AUDIO`, `SRC_LIBULTRARE_DATA`, `SRC_GU`, `SRC_PORT*`) must be defined exactly once in the compiled set or in `port/`. Symbols that live in EXCLUDED files (`libultra/io/*`, `libultrare/io/*` except `vitbl.c`, `libultra/os/*`, `libultrare/os/*`, `sched.c`, `rmon.c`, `vi.c`, `src/*.s`) must be provided by `port/src/libultra.c`, `n64stubs.c`, `random.c`, or `ucode.c`.
2. **Duplicates.** No symbol defined twice across the compiled set (watch `sp_*` stacks, `rmon*`, `os*` shims, segment markers).
3. **Syntax.** Every touched file must parse; `./build-pc.sh` is the final word.
4. **Docs render.** After any change to a tracked `.md`, run
   `python tools_pc/check_md_tables.py` and `python tools_pc/check_docs_media.py`
   (D1241/D1242). A markdown doc is verified by its *rendered* structure, not by
   reading the file: an empty table-delimiter cell makes a whole table disappear
   from the published page, a raw `|` inside a code span silently drops the tail
   of that cell, and an `width=` above an image's native pixel size renders it
   upscaled. Published pages stay under 12 MB of GIF footage each.

Run `/linkcheck` for this sweep. Record new findings in `docs/dev/findings.md` §F/§H style (next `Dxx` label after the last used) and add the label to the §F index.

## Orchestrator operating rules (all harnesses)

**Dispatch ceiling (maintainer rule, 2026-10-23): one subagent at a time, alongside
the lead.** Never run more than one subagent plus yourself — no multi-lane fan-out,
no parallel review panels, no workflow that launches several children and consumes
them at a barrier. Sequence the plan: dispatch one lane → integrate and re-verify →
commit → dispatch the next. Any harness workflow call must carry
`globalConcurrencyLimit: 1` and `maxSubagentSpawnsPerRun: 1`. Parallel fan-out only
when the maintainer asks for it explicitly in the current request. Details in
`docs/dev-process.md` §9; the breach this rule came from is `## D1127`.

**Thinking ceiling for children (maintainer rule, 2026-10-23): never above
`medium`, and default to `low`/none unless the issue is genuinely hard.** High
thinking burns tokens and time for no gain on build/run/grep/doc lanes. Enforced
in harness config (`subagents.maxThinking: "medium"`, `agentOverrides` pinning
worker/developer/coder/implementer/develop/delegate/scout to `low`, reviewer/oracle/
advisor/evidence-auditor/researcher to `medium`), so an over-budget request fails
before the child starts. Do not trust agent defaults — the builtin `worker` family
shipped at `high`. Check with `subagent({action:"models"})` and pass an explicit
suffix on the launch (`model: "<provider>/<id>:low"`, `:medium` only for a hard
diagnosis); the `thinking` tool parameter is watchdog-only and ignored at dispatch.

Applies to every orchestrator session — the local LLM driving via pi and
Claude alike. The lead owns judgment, planning, and the verification gate.

**Doc load order — read deliberately, not everything** (context is scarce):
- **Tier 0 — always (auto-loaded):** `AGENTS.md` (plus `CLAUDE.md`, which
  imports it, on the Claude side).
- **Tier 1 — every session start:** `docs/HANDOFF.md` (current state + next
  task + environment — rolling local working file; may be absent in a fresh
  clone, then read the README "Status" section instead); `docs/ROADMAP.md`
  (the single tracker — grep `docs/dev/roadmap-index.csv` for the relevant
  row(s), then read only those rows); `docs/porting-notes.md` (recurring bug
  classes — grep `docs/dev/porting-notes-index.csv`, read the relevant
  entries; both CSVs regenerate via `tools_pc/gen_tracker_indexes.py`);
  `docs/dev-process.md` if you may dispatch a
  subagent this session (read it NOW, not at dispatch time).
- **Tier 2 — on demand, never start-to-finish:** `docs/internals.md` (the
  section you need); findings via `docs/dev/findings-index.csv` then the
  specific `## Dxx` entry in `docs/dev/findings.md` (`grep -n '^## D<nnn>'`,
  read with offset/limit; combined-label rows like `D266-D269` are one entry
  — a search for `D267` coming up "missing" is expected);
  `docs/dev/HANDOFF-ARCHIVE.md` → prior-session narrative (only when
  tracing one fix's history).

**Session preflight — first few tool calls, before acting.** Having a
concrete "next step" from the handoff is NOT license to skip this: read the
Tier 1 docs (you will re-derive catalogued bugs without them), skim the
README "Status", and note that tree hygiene (§Tree hygiene & release gate)
applies to anything you commit.

**Dispatch preflight — EVERY subagent spawn, no exceptions.** A brief is
INVALID without: **FILES YOU MAY TOUCH** (disjoint from every other running
agent); **BUDGET** (`<= N build->run->inspect cycles` or `~M min`); **ON
EXPIRY** (stop, revert temp probes, write up what you have in
`docs/dev/findings.md` §F with an explicit confidence rating — a good
write-up of a half-solved bug is a deliverable); **KNOWN-GOOD / RULED OUT**,
**CONSTRAINTS** (no game-logic changes; ABI/layout/format only; `#ifdef
PORT`; documented in §F), **REPORT** shape; **VERIFY** (the exact
`tools_pc/verify.sh` / probe invocation that proves it done, or "runtime
verification impossible here; a human must run X"); and the instruction to
read `docs/porting-notes.md` first and append any generalisable quirk.
Full template: `docs/dev-process.md` → "Investigation-brief template".

**Verification cadence (integrator / overseer).** Per merged patch: single-
frame `GE_PCDUMP` capture diffed against the committed golden baseline (do
NOT gate every patch on a long soak). Per batch: one 60s `-level_09`
crash-free run. Subagents on small disjoint subsystems don't run the game —
the overseer verifies. **A sweep result is not evidence; a reproduced result
is:** gate verdicts run at `-j 1` with the GPU idle (`-j 2/3` is coverage
smoke only — parallel runs drift wall-clock pacing, D966 class); a
REGRESSION row is actionable only after one single-level rerun
(`tools_pc/verify.sh <level> --json`) confirms it. Name/head every sweep log
with branch, tip sha, exe md5 and date.

**Branch topology — before claiming something is not implemented.** History
is squashed and there are many branches/worktrees; check in order:
`git grep <symbol> HEAD` (the tree is ground truth, the log is not), then
`git branch --contains <sha>` / `git ls-tree <branch> <path>` (a feature can
exist only on an unmerged branch — the deliverable is "cherry-pick it").
Never infer implementation status from a doc mention.

**Worktree discipline.** Every handoff states, in its FIRST line: cwd,
branch, tip sha. Never assume the current checkout is the branch the task
means (`git worktree list`). One writer per worktree; if two agents need the
same area, one gets a worktree.

## Phase status

Do not keep a status summary here — it goes stale. Open work, known issues
and decisions owed: **`docs/ROADMAP.md`** (the single tracker; its rows are
indexed in `docs/dev/roadmap-index.csv` for grep-based lookup). Current
release state: the README "Status" section.
