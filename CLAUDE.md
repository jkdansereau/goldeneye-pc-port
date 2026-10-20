# CLAUDE.md — GoldenEye 007 PC port

This file auto-loads every session. The operating manual — non-negotiables,
tree hygiene, doc load order, session/dispatch preflight, verification
cadence, branch topology, worktree discipline — is in `AGENTS.md` and is
shared verbatim with the other harnesses (the local LLM driving via pi
loads it directly):

@AGENTS.md

This file adds only the Claude-harness specifics. The project subagent
roster lives in `pi/agents/` (build-runner, doc-sync, pairing,
sweep-watcher — mirrored for both harnesses); the generic worker roles
(mechanical-coder, refactor-bot, repo-mapper, test-writer, triage) live in
`~/.claude/agents/` on the Claude side and `pi/agents/` on the pi side.

## Local LLM dispatch (cost-free, data-local worker)

Local models run on this machine through **pi**. The providers are in
`~/.pi/agent/models.json`. Each server and its launch profiles live under
`$HOME/tools/`: ninfer (`ninfer-coding.bat` / `ninfer-quality.bat`, :8080),
basalt (`basalt-{balanced,quality}.bat`, :8081), Strata, and unsloth (:8888).
Only one big model fits in VRAM at a time, and **the maintainer chooses which
one is loaded**. Treat the worker as a subagent whose compute runs on-machine,
for scoped, checkable work. The lead still owns judgment, planning, and the
verification gate.

- **Method (decided 2026-10-18; replaces the `delegate-local` MCP /
  LiteLLM route, which cost too much Claude usage: long blocking calls let
  the prompt cache expire, and failed runs were re-sent):**
  1. Check that a server is up: GET `<baseUrl>/models` for each local provider in
     `models.json`.
  2. Write the brief to `scratch/briefs/<task>.md` (FILES / BUDGET / VERIFY /
     REPORT, exact facts, "report only what you ran"; the report goes to
     `scratch/out/<task>.md`).
  3. Launch it from the task's own worktree, as a **background** Bash call:
     `PI_OFFLINE=1 pi -p --no-session --no-approve --model <provider/id>
     @scratch/briefs/<task>.md "Do the task in the brief." < /dev/null >
     scratch/out/<task>.log 2>&1`
  4. When it exits, read only the report, **re-run its VERIFY yourself**, and
     review the diff.
- **Gotcha:** without `--no-approve` and `< /dev/null`, pi blocks on its
  project-trust prompt for any directory missing from `~/.pi/agent/trust.json`.
  The process stays alive but never contacts the server (no TCP connection,
  empty log).
- **pi has no permission gate.** The worker can run any shell command, so
  give each run its own worktree and a file allowlist in the brief, and
  review the diff before landing.
- **Dispatch when ALL hold:** narrow blast radius, clear spec, output checkable
  by a build/test/diff. Keep on Claude: ABI/handedness/format reasoning, novel
  debugging, anything you can't cheaply verify.
- **Backend reality:** one inference slot, so dispatch **sequentially**. A
  27B-class worker will confidently fabricate when a read fails, so always
  spot-check its artifact against the real files. Shell tools (`grep`, `sed`,
  pipes) work in its shell (corrected 2026-09-04).
- **Landing delegate output on its own branch: branch off `main` explicitly,
  never off whatever's currently checked out.** (2026-09-12: a delegate's
  docs-only writeup got `git branch <name> <sha>` where `<sha>` happened to
  sit on top of an unrelated in-flight feature branch — the resulting PR
  silently carried that branch's whole history, including code that had
  since been reverted, and it only surfaced as a CI failure (a stale
  env-probe-index check), not from inspecting the diff.) Before creating the
  branch, confirm you're branching from `main`/`origin/main` HEAD, not from
  `HEAD` of the session's current checkout; after pushing, sanity-check with
  `git log --oneline main..<branch>` that it contains only the commit(s) the
  delegate's task actually produced.
- Fits the **dispatch preflight** rules (FILES / BUDGET / ON EXPIRY /
  CONSTRAINTS / REPORT) in `AGENTS.md`: write the brief file to that shape.
