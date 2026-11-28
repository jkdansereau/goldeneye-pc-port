---
title: Development Process
description: The investigation workflow behind the port; task budgets, file partitioning, and the finding-log discipline used across sessions and agents.
---

## How this port is developed

Most of this port's work is not writing code; it is **diagnosis**: figuring
out which N64 hardware or ABI behavior a piece of unmodified game code is
silently relying on, and satisfying it in the `port/` layer without touching
the game's logic. A lot of that diagnosis is done with LLM coding agents, and
the workflow below is what makes that productive rather than chaotic.

For the project context (the two-model split, the timeline, and an honest
assessment of what did and did not work), see
[`dev/agentic-development.md`](dev/agentic-development.md).

It is adapted from Chris Lewis's write-up
[*"Decompiling a Nintendo 64 Game in 84 Days"*](https://blog.chrislewis.au/decompiling-a-nintendo-64-game-in-84-days/)
(Snowboard Kids, 2026), an AI-assisted decompilation that ran several times
faster than its predecessor. That project bit-matches compiler output;
this one matches runtime behavior, so the mechanics differ; but the
project-structure lessons carry over directly.

### Diagnosis is unrestricted; only the fix is constrained

AGENTS.md non-negotiable #2 restricts *changing* `src/game` behavior. It
has never restricted *investigating* it. An agent that stops short of
naming the exact `src/game` struct, field, or logic responsible for a bug
— because touching that file "feels" off-limits — is doing worse
diagnosis than the rules require, not better compliance with them.
Several of this port's hardest, highest-impact bugs (D209, D210, D255)
were exactly this shape: a `src/game` state variable reading wrong,
root-caused only by tracing fully into the game file that owned it.

Every investigation should end able to say which of three buckets
applies:

- **(a) ABI/layout-class.** The true cause is a struct-layout or
  pointer-width misread introduced by the 32→64-bit transition — in a
  ROM-serialized record or a live runtime struct/union alike. Fixable
  under the narrow exception, entirely inside the game file under
  `#ifdef PORT`, no sign-off needed. Check `docs/porting-notes.md` §A1
  first (the pattern's tells + worked examples) — this is the most
  common shape a "`src/game` behavior looks wrong" report turns out to
  have.
- **(b) Port-layer bug that merely manifests through game state.** The
  game code is reading state that's correct for what N64 would have
  produced; something in `port/` (a shim, fast3d, frame timing, an
  uninitialized or mis-ordered port-owned value) is what actually
  differs. Fixable entirely in `port/`, no `src/game` touch, no sign-off
  needed.
- **(c) Genuine game-logic behavior difference.** The decomp's
  byte-identical control flow, given verified-correct inputs, provably
  diverges from real N64 behavior. Rare, and requires the rule-2
  sign-off procedure (§7 below) before any `src/game` edit.

Bucket (c) is rare by design — most bugs that look like (c) turn out to
be (a) or (b) in disguise — but ruling it in or out requires actually
tracing the state to its source, not stopping at the file boundary.
"This state lives in `src/game`" is a reason to keep tracing, not a
reason to stop.

## 1. Every investigation task gets a visible budget

An open-ended tool; for them the permuter, for us "rebuild and run the game
and stare at a frame dump"; wrecks throughput when an agent will grind it
indefinitely. Giving the agent a **deadline it can see** lets it trade
tool-time against thinking and decide when to give up.

So every investigation brief states:

- a **budget**; "≤ N build → run → inspect cycles" or "~M minutes"; and
- the **fallback on expiry**: stop, revert any temporary probes, and write up
  what was found with an explicit confidence rating. A good write-up of a
  half-solved bug is a deliverable, not a failure.

The budget scales with the project's maturity. Early bugs are cheap (one-line
truncations, off-by-ones) and get a tight cap; once those are gone the
survivors are structural (matrix handedness, serialization formats) and get
more room.

## 2. A shared, append-only learnings file

Lewis's agents recorded generalisable IDO quirks in a learnings file; later
agents read it and did better. Our equivalent is
[`porting-notes.md`](porting-notes.md); the recurring N64→PC bug classes,
each entry a terse index into the full
[`dev/findings.md`](https://github.com/jkdansereau/goldeneye-pc-port/blob/main/docs/dev/findings.md)
log. Every investigation brief links it, and every investigation ends by
appending any new generalisable quirk.

The classes it currently tracks:

- pointer-width struct growth (32→64) in ROM-serialized or pun-allocated
  structs; the dominant class;
- 16-byte host `Gfx`/`Vtx` vs 8-byte N64; reservation and copy sizing;
- big-endian rodata read on a little-endian host: `f32` word-pairs, header
  offset tables, packed bitfields;
- N64 hardware idioms the software RSP does not emulate (fill-rect Z clear,
  LOD/detail tiles, segment-address folds);
- whole serialized formats are converted by an **offline sidecar** rather than
  patched at runtime.

**Two process lessons from the sibling GEVR VR port** (same decomp lineage,
reference-only survey in `scratchpad/GEVR-TRIAGE.md` item D — their corpus
hit both repeatedly enough to name them): (1) **a grep standing in for a
read** — a site list built by grepping one helper name or spelling misses
siblings spelled differently or living in an adjacent file (their own
missed-smoke-scissor-site example); treat a grep-built site list as a draft,
not a census, until it's been read against. (2) **write the falsifier before
the run** — state up front what result would kill the hypothesis ("if X
survives, hypothesis Y is dead"), not just what would confirm it; this fits
the existing budget/findings discipline directly and costs one sentence per
brief.

## 3. Parallelise by file, consolidate often

Lewis ran multiple git worktrees and found the real cost was
*synchronisation*. For parallel investigation agents the same rule applies:

- **At most one agent lane at a time** (see §9: the maintainer dispatch ceiling).
  Partitioning still applies to that one lane, and it is what makes the *next*
  lane safe to start: consolidate the lane's result into a clean tree before
  dispatching its successor.
- **Partition tracks by the files they will touch**, so patches never collide.
  A task that can't be cleanly file-partitioned shouldn't be parallelised.
- Each agent reverts its own temporary probes before reporting, leaving only
  committed, env-gated, capped diagnostics; and never touches another track's
  uncommitted edits.
- One integrator merges each track with its write-up, then the next round
  starts from a clean tree. Investigation branches are not allowed to drift.

## 4. Spend the cheap automated pass before spending agent time

Before dispatching an investigation agent:

- confirm the build is green and the link is clean;
- run the existing env-gated probes for the area and attach their output;
- capture a baseline frame dump;
- grep the finding log for a prior instance of the same bug class;
- check the [Perfect Dark port](https://github.com/perfect-dark-pc-port/perfect_dark) for
  the analogous code; same engine family.

Then hand the agent the *findings*, not just the problem.

## 5. What does not transfer from the decomp workflow

- **The match-percentage loop.** This port doesn't bit-match. "Done" is: no
  fault, and visually correct against N64 reference footage.
- **"Understanding the function is the easy part."** True when decompiling;
  inverted here; the hard part is identifying the implicit hardware/ABI
  contract the already-readable C depends on.

## 6. Keep PR/git-history noise low

A session produces a lot of small, independently-verifiable units of work;
one Dxx row, one docs pass, one mechanical fix. Left unmanaged that turns
into a pile of small open PRs that's harder to review than the work
justifies. Rules:

- **Squash-merge single-purpose and docs-only PRs.** The repo has squash
  merge enabled; use it (`gh pr merge --squash --delete-branch`) for anything
  whose in-branch commit history (iteration, probe-add, probe-strip) isn't
  itself useful to keep; which is most PRs. Reserve a plain merge commit for
  a PR whose individual commits are each a distinct, reviewable unit someone
  might want to `git revert` independently (e.g. this session's PR #50: a
  fix commit + a separate analysis-only commit).
- **Batch same-session, same-flavor docs updates into one PR/branch**
  instead of opening a new PR per finding row. A runtime re-check that
  updates one `findings.md` row (like #48) doesn't need its own PR if
  another docs-only branch is already open in the same session; fold it in.
  Only split into separate PRs when the pieces have genuinely different
  review/merge timing (e.g. one needs a human playtest, the other doesn't).
- **A branch takes only the change it's named for.** Don't let unrelated
  housekeeping (a stray gitignore fix, a config tweak) ride along on an
  active feature/fix branch just because it's the one checked out; cut a
  separate branch, even for a one-line change.
- **Stacked PRs declare the dependency in the title/body** ("step 2 of N,
  step 1 is #N") and get rebased/merged in order promptly; don't let a
  later step sit open so long the earlier step's content drifts under it.
- **Triage the open-PR list at least once a session**, ordered by
  time-to-close (docs-only and non-draft first, human-playtest-gated last).
  A PR idle long enough that `main` has moved past the finding rows it
  touches is **stale, not just old**; check for real textual conflict
  (`git merge-tree`), not just calendar age. If `main` already has more
  current information than the PR (a bug the PR still lists `OPEN` that's
  since been fixed and verified), **close it rather than force a merge or
  spend a cycle rebasing it**; re-derive only whatever part of its content
  is still true as a fresh, small PR against current `main`. Merging stale
  content back over newer information is a regression, not a save.
- **Commit/tree hygiene is a standing rule, not a per-session judgment** —
  see AGENTS.md §Tree hygiene & release gate. In short: no local absolute
  paths or usernames in tracked files (use the placeholder convention), no
  contributor emails in prose (name + PR number), every vendored third-party
  license declared in `NOTICE`, no bulk ROM-derived captures in the tree
  (capture output dirs are gitignored — keep them on disk, untracked), and
  one batched commit per session rather than one per approved fix.

## 7. The rule-2 sign-off procedure (genuine `src/game` behavior changes)

Use this only for bucket (c) from the diagnosis framing above — never for
the ABI/layout exception (§A1-class fixes need no sign-off, only
documentation) and never for anything expressible in `port/`.

**To request sign-off, the write-up must state:**

1. The exact `src/game` file:line and the specific behavior being
   proposed for change.
2. **Proof of divergence.** Given verified-correct inputs — i.e. every
   upstream ABI/layout suspect (§A1) and every port-layer suspect has
   been checked and ruled out, with the ruling-out cited — the
   byte-identical decomp code still produces behavior that differs from
   real N64 reference behavior. Name the reference (a capture, documented
   prior N64 behavior, a cited external source). "It looks wrong" is not
   proof; "it disagrees with `<reference>`, verified by `<method>`" is.
3. Why the fix cannot be expressed in `port/`, and why it does not
   qualify under the ABI/layout exception — the two questions that must
   be answered "no" before this procedure applies at all.
4. The proposed fix, scoped as tightly as possible to the one named
   behavior, plus a same-engine precedent if one exists — the Perfect
   Dark port is the standing reference; cite the analogous PD change the
   way `docs/dev/WIDESCREEN-FOV-PLAN.md`'s "Rule #2 exception framing"
   section did.

**Granting.** The user reviews the above and replies with an explicit
go-ahead in-thread. There is no implicit or inferred sign-off: silence,
"seems reasonable," a prior similar grant, or approval of a *different*
behavior in the same file do not carry over to a new request.

**Recording.** Every sign-off gets its own `docs/dev/findings.md` entry
(next `Dxx` label), tagged **`RULE-2-SIGNOFF`** in its status line
alongside the normal finding classification, and recording: the request
as stated above, the grant (quoted or summarized, with date), and the
resulting diff. Add the label to `findings-index.csv` like any other row,
so `tools_pc/gen_findings_index.py` keeps it discoverable — chat history
is not the record of approval; the finding entry is.

**Constraints that still apply after approval:**

- Still `#ifdef PORT` — the N64 build is untouched, and the `#else` arm
  (or the file's un-PORT-guarded default) still matches the original
  decomp exactly.
- Still scoped to the one named behavior — a grant is not a standing
  license; a different behavior difference in the same file needs its own
  request, even if related.
- Still fully documented in the `RULE-2-SIGNOFF` finding entry — that
  entry is the permanent record of *why* this specific exception to
  non-negotiable #2 exists.
- If the fix would visibly change behavior at *default*
  settings/difficulty/region beyond the one bug being fixed, treat that
  as a signal the scope drifted mid-implementation — stop and go back for
  a fresh sign-off on the wider scope rather than shipping it under the
  narrower original grant.

This generalizes the ad hoc precedent in
`docs/dev/WIDESCREEN-FOV-PLAN.md`'s "Rule #2 exception framing" section (a
real, already-granted case, kept as historical record) into a reusable
process; new requests cite this section rather than re-deriving the case
for a process each time.

## 8. LLM session discipline (model tiers, data-before-edit, context resets)

Standing rules for LLM-agent sessions, fixed 2026-10-09 after the session
forensics on the #150 cull hunt (pi session `01a11ec6`, 2026-10-09): a
27B 4-bit-quantized default model spent an evening firing unvalidated
render fixes at the maintainer for A/B (four consecutive failures), and
the mid-session compaction summary promoted an unvalidated hypothesis to
"diagnosed" — the post-compaction turns then built three more fix
candidates on that false premise. The loss was model + discipline, not
retrieval; the rules below are the zero- and low-cost countermeasures.

- **Model tiers.** Planning, diagnosis, and anything that touches a
  contested claim run on the strongest model available — the frontier
  `openrouter/deepseek/deepseek-v4-pro` (no local contention) or, with
  the local backend switched, `strata-coder-hard`. Only ONE local backend
  can run at a time (ninfer ↔ strata), so the **standing backend is ninfer** and the
  session default is its model (`qwen3.8-27b-nvfp4full`, the
  `ninfer-coding.bat` 4-bit daily driver). The strong *local* tier is
  the same backend under `ninfer-quality.bat` (groupwise-int
  `qwen3.8-27b`, 200k ctx) — a launcher restart, not a backend
  switch; the strata 125B remains the top local option at the cost of a
  full switch. Mechanical labor — builds, captures,
  log triage, golden sweeps, doc sync — goes to the ninfer models via
  the model-pinned subagent roles in the `pi/` package (see
  `pi/README.md`): 4-bit for build/capture/triage/doc-sync, and
  `pairing` pinned to `inherit` so the reasoning step follows the
  parent session’s tier. 4-bit is never a planning or diagnosis model.
  **From a Claude lead session** (2026-10-18), local work is dispatched
  headless through pi as a background job (brief file in, report file
  out). The recipe is in `CLAUDE.md` "Local LLM dispatch"; the
  `delegate-local` MCP route is retired.
- **Data before edit.** If a probe log for the current hypothesis
  already exists on disk, the next action is *analyzing it*, not building
  another fix candidate. The maintainer gates only the final candidate;
  intermediate variants are judged by the golden sweep (regressions are
  machine-detected), not by maintainer A/B — one A/B is the gate, not
  the test harness.
- **Context resets.** After a second failed maintainer A/B, or after a
  compaction whose state is contested, do not continue the session: write
  a HANDOFF brief and start a fresh session from it. Compaction summaries
  must carry an **evidence ledger** — one line per live hypothesis tagged
  `refuted` / `unvalidated` / `validated (<artifact: log, golden frame,
  maintainer A/B, commit>)`, and `"diagnosed"` is forbidden for any fix
  lacking a maintainer A/B or a passing golden sweep. The
  `pi/extensions/compaction-ledger/` extension encodes this prompt (and,
  with `GE_COMPACT_MODEL`, summarizes on a stronger model than the
  session's labor model).
- **Regression triage first.** Before any probe or theory on a bug,
  ask when it first appeared. If a release window is known, list the
  commits in `git log <good>..<bad>` that touch the subsystem and run the
  off switch each of them shipped with, one run per switch. The #150
  wall-hug see-through (D579) spent days on cull/ucode/guard-band probes; a
  single `GE_NEARCLIP=0` run named the v0.5.0 feature (D543) and the fix
  was one line. Corollaries: when an A/B refutes a layer, leave that layer;
  when a probe shows the code behaving correctly, pivot instead of probing
  deeper; a delegated decode is a cross-check, never the lead.
- **Reconciling two development lines is frontier work, not mechanical
  work.** Resolve code conflicts hunk by hunk with an explicit rule
  (shared code → the newer line; a feature on one side only → keep it;
  union only when both are genuinely needed). Scripts may extract and diff
  conflicts; they must not decide them — a scripted "take theirs + append
  ours-unique" union produced duplicate definitions across a dozen files
  (hard compile failure) and duplicated doc prose. After any scripted
  union, run a duplicate-definition check (or just the build) before
  calling the tree merged. Real duplicates differ from `#ifdef`/`#else`
  pairs (`sysSleep`, `rcRunConverter`, `crashHandler`), which a naive grep
  also flags.
- **Local worker: no merge decisions.** It is good at extraction, log
  parsing, index regeneration, and writing a finding entry from a
  symptom/cause/fix triple a frontier model already established.
- **Harness results need a reproduction before entering a summary.** The
  evidence-ledger tags above apply to harness observations as well as code
  hypotheses (a compaction summary carried "frigate/statue REGRESSION"
  forward as a finding; it was `-j 2` jitter).
- **Budget reviewers by hunks, not branches.** A fresh-context reviewer
  handed the specific hand-resolved files finishes in minutes; handed the
  whole merge it re-reads the repo.
- **Briefs are mandatory** (§1): no investigation kickoff without a
  BUDGET line and a filled brief template — including the MODEL line
  below, so the tier choice is visible in the brief itself.

### Parking a session mid-plan

When a session ends with unfinished plan, write `docs/HANDOFF.md` with four
fixed blocks: (1) branch, tip, worktree (cwd first line); (2) what is
verified, each with an artifact path; (3) what is owed and by whom
(maintainer-only hardware vs. an agent); (4) next steps in order. A reviewer
should be able to resume without re-running anything.

## 9. The orchestrator's dispatch loop (multi-lane on a shared local model)

From the 2026-10-20 session (mod-setup-fuzz + netplay P0 lanes, both on the
same local 27B backend):

- **Dispatch ceiling: one subagent at a time, alongside the lead (maintainer
  rule, 2026-10-23).** Never run more than one subagent plus yourself. No
  multi-lane fan-out, no parallel review panels, no "launch four lanes and
  consume at a barrier" workflow — a 4-lane dispatch on 2026-10-23 was stopped
  by the maintainer mid-flight and the maintainer had to police it (`## D1127`).
  Sequence the plan instead: dispatch one lane → integrate and re-verify its
  result → commit → dispatch the next. If a harness workflow call is used at
  all, it must carry `globalConcurrencyLimit: 1` **and**
  `maxSubagentSpawnsPerRun: 1` so the ceiling is enforced by the harness and not
  by my restraint. Parallel fan-out is allowed only when the maintainer asks for
  it explicitly in the current request, and only for that request.
- **Thinking ceiling for children: `medium` maximum, `low`/none by default
  (maintainer rule, 2026-10-23).** High thinking on a lane costs tokens and
  wall-clock time for no gain on mechanical work (builds, gate runs, greps, doc
  appends). **Agent defaults are not safe**: the builtin
  `worker`/`developer`/`coder`/`implementer`/`develop` family shipped with
  `thinking: high`, so the same dispatch that broke the concurrency rule also ran
  four high-thinking children silently. Harness config now enforces the ceiling
  (`subagents.maxThinking: "medium"` rejects an over-budget request *before the
  child starts*; `subagents.agentOverrides` pins the worker family +
  `delegate`/`scout` to `low`, and `reviewer`/`oracle`/`advisor`/
  `evidence-auditor`/`researcher` to `medium`). `subagent({action:"models"})` is
  the authoritative read of what a lane will actually run at — check it before a
  dispatch that matters. Escalate to `medium` only for a genuinely hard diagnosis,
  and say why in the brief. A per-launch override must use the **model suffix**
  (`model: "<provider>/<id>:low"`, `:medium` when earned); the `thinking` tool
  parameter is watchdog-only and silently ignored at dispatch, so "I set thinking"
- **Lanes must not sit in a long `sleep` holding one bash call open, and must write their report as they go**
  (maintainer efficiency rule, 2026-10-23). A 300-second `sleep` to wait out a soak produced repeated
  "tool 'bash' open for 240s" attention signals that cost the maintainer's attention and bought nothing. The
  correct shape is a detached run plus **bounded polls (<= 120 s each)** that also read the progress log and the
  memory CSV, so every wait is also a measurement. Write the report incrementally — append each test's block as
  it finishes: the T7 lane was cut mid-flight with its report unwritten and the lead had to rebuild the whole
  result from raw logs. The data survived; the lane's judgement did not. Corollary: every gate block a lane runs
  should print its own verdict line into its own log, so a stopped lane is still harvestable.

- **A lane's throughput is bounded by the shared backend, not by its budget.**
  N lanes plus the orchestrator session all serialize on one inference
  server. "No activity for 60s" is not a stall by itself — read the
  transcript first (a build-reading turn on a local 27B takes minutes).
  Intervene on *patterns*: two-plus turns on the same dead end, a fix aimed
  at an environment symptom (phantom rc), or a refuted premise that hasn't
  been acted on yet.
- **Verify the evidence, not the verdict.** A lane's FAIL/PASS line is only
  as good as its command pipe. 2026-10-20: a three-region sweep reported
  FAIL ×3 on every file, but the log line before each verdict was
  `bash: /tmp/sweepcmd.txt: No such file or directory` — a broken harness,
  not the compiler. The steer that landed it: run the compiler directly,
  read its actual output, and never edit source on a verdict from a harness
  whose command delivery failed. Same class: silent rc≠0 from gcc via a
  Python subprocess (the msys→native boundary kills cc1; gcc from an agent
  shell must go through a `.ps1` file) — the verdict is evidence about the
  *pipe*, not the code.
- **A steer's value = facts the child cannot derive.** A local model spends
  turns per fact. One steer carrying (a) a corrected premise, (b) a trimmed
  gate with its rationale, (c) an environment fact (stale-binary tell, PATH,
  data junction), or (d) a pre-answered design point is worth ten of its
  turns. A steer that only says hurry is worth negative: it burns a
  shared-backend turn and buys nothing.
- **Gate-trim with rationale, not gate removal.** Each ritual exists to
  catch a named failure class (region-conditional breakage in touched files;
  faithful-build runtime drift). When a full build buys nothing against that
  class (the file in question doesn't compile there; the option is off in
  the faithful source set), replace it with the *proof the class cannot
  occur* (syntax sweep of touched files + proof the excluded sources are not
  compiled + an additive diff) and keep the one runtime gate (golden
  frames). Say the trim in the steer so the lane's report cites the trimmed
  gate, not the old one.
- **Interleave docs during builds.** The longest wait is the build; a lane
  (or the orchestrator) that sits on a 5-minute build while a 5-minute doc
  task (findings entry, NOTICE, provenance block) waits pays the backend tax
  twice.
- **Integration = re-verification of the claim, not trust of the report.**
  Run the cheap half of each headline number yourself (the selftest env-var
  run, index `--check`s, `git status` for scope, the exe mtime + relink
  evidence against the stale-binary tell). The 2026-10-20 merge gated on the
  lead re-running the selftest (122/0 confirmed) and a pal relink before
  `git merge`.
- **Merge discipline on diverged doc files.** A lane that branched before a
  doc commit merge-conflicts on it (2026-10-20: the lane's findings.md
  predated the D1054 entry). Resolution is "keep both" hunk by hunk: the
  branch's updated block plus the newer main-only entry — then grep the
  newer entry's heading to confirm it survived, and re-run the index
  `--check`. A lane's "index is stale" is often worktree lag; re-verify on
  main before chasing it.
- **High thinking on the local model can overthink — wrangle it.** (maintainer note,
  2026-10-21) At `thinking: high` the 27B backend can sit inside a single
  thinking block for many minutes, and occasionally loop. "Active but
  long-running" is not by itself a stall — read the transcript first. When
  a turn shows no tool activity and the tail shows no forward progress, or
  the same reasoning repeats across two-plus turns, steer with an ACTION,
  not more context: "stop planning — make the one concrete edit / run the
  one command now". A steer that adds design material to an overthinker
  feeds the loop; a steer that demands the next physical step breaks it.
- **Steer forceful, not polite.** (maintainer note, 2026-10-21) Short and
  imperative; no "please", no rationale paragraphs the child can re-deliberate
  about. A courteous steer is absorbed as one more piece of context and
  re-weighed; a direct order ("stop reading; make the first edit now")
  changes behavior within the turn. Rationale goes in ONE clause, if at all —
  the force is the point.
- **Watch long lanes on a timer, not on hope.** A long async lane on the
shared backend gets a recurring check-in schedule (2026-10-21: the co-op P1
lane ran a 20-minute `schedule.create` tick: a fast read-only `scout` tails
the run's `status.json` + `output-0.log` and returns a 5-line verdict —
state, last activity, trend: forward / same-dead-end / long-thinking / stalled /
terminal). Act on the TREND line, not the elapsed clock: steer per the
overthink rule above when the trend says so, and delete the schedule the
moment the lane reports terminal.
- **One golden at a time per box, GPU idle, serial.** Never run a
  golden-frame verification concurrent with another lane's build/golden —
  wall-clock drift contaminates both. Batch a set of owed golden gates into
  one run after the last lane merges.
- **Wrap-up leaves no uncommitted lane.** The session ends only when every
  dispatched lane is merged or written up at expiry; a run handed to the
  next session with uncommitted work becomes archaeology. HANDOFF's first
  line (branch/tip/worktree) plus a per-lane "integration steps" block
  (review points, gate evidence, provenance to verify byte-for-byte) is the
  handoff contract.

## Investigation-brief template

```
TASK: <one bug, one subsystem>.
READ FIRST: docs/porting-notes.md; docs/dev/findings.md <specific Dxx entries>.
FILES YOU MAY TOUCH: <disjoint from any other in-flight work>.
KNOWN-GOOD / RULED OUT: <list; do not re-investigate>.
PRE-FLIGHT ATTACHED: <probe output, baseline capture, PD-port pointer>.
MODEL: <tier + model id, per §8 — planning/diagnosis on the strong
  model; mechanical labor delegated to the pi/ subagent roles>.
BUDGET: <N build->run cycles / ~M min>. On expiry: revert probes, write up with confidence.
CONSTRAINTS: diagnosis may trace as deep into src/game state as the evidence
  needs — name the exact struct/field/logic responsible before concluding
  which bucket applies (see "Diagnosis is unrestricted" above). The FIX is
  still constrained: no src/game behavior changes unless (a) it's an
  ABI/layout-class struct-layout or pointer-width misread — check
  docs/porting-notes.md §A1 first; #ifdef PORT; documented in the finding
  log under §F/D3x — or (b) it's fixable entirely in port/ (no src/game
  touch). A genuine game-logic behavior difference (bucket c) is NOT
  authorized by this brief — stop and write up a rule-2 sign-off request
  per docs/dev-process.md §7 instead of applying it.
VERIFY: <the exact tools_pc/verify.sh (or probe) invocation that proves this done; or, if runtime verification is impossible in this environment, say so and name what a human must run>.
REPORT: (a) root cause + file:line evidence  (b) fix diff, or why not
        (c) probes left in tree  (d) confidence.
        Append any generalisable quirk to docs/porting-notes.md.
```
