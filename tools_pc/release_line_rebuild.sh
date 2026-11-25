#!/usr/bin/env bash
#
# release_line_rebuild.sh — hygiene rebuild of a release line.
#
# What it does: re-authors the commits whose identity appears on the bad side
# of the repo's .mailmap, over the range <base>..<tip> ONLY. No squashing, no
# clustering, no reordering: merge structure, dates, messages, patches and
# every other identity are carried verbatim. The result is a new branch in a
# scratch clone.
#
# Why the rewrite is range-limited (see docs/dev/findings.md ## D1144):
#   * git filter-repo works through git fast-export, which silently drops
#     gpgsig headers. Exporting the public base would strip the signatures off
#     signed base commits and move the public tag. Only <base>..<tip> is
#     exported, so everything at and below <base> stays byte-for-byte put.
#   * Commits that need no change are re-serialized byte-identically by
#     fast-import, so unaffected commits inside the range keep their shas; only
#     the re-authored commits and their descendants get new shas.
#   * This repo's .mailmap uses the '=' form. Neither git's own mailmap engine
#     nor filter-repo's mailmap parser applies those entries (filter-repo reads
#     the key name as "= <name>"), so --use-mailmap is a silent no-op here.
#     This script normalizes the file to the plain two-identity form in a temp
#     file and passes that with --mailmap.
#
# Boundaries: never pushes, never writes to the source repo, creates no refs in
# the source repo. The clone it creates has its push URL disabled.
#
# Usage:
#   tools_pc/release_line_rebuild.sh \
#       --source <repo> --clone <fresh-clone-dir> \
#       --base <public-base-rev> --tip <line-tip-rev> \
#       --out <log-dir> [--branch <result-branch>] [--replace-text <file>]
#
# --source/--clone/--base/--tip/--out are all required; there are no default
# paths. --branch is a refname and defaults to release/v0.7.0.
#
# --replace-text (optional, AGENTS rules 6-7 content scrub): a git filter-repo
# replacements file (`literal==>replacement`, `regex:...==>...`), applied to
# blobs AND commit messages over <base>..<tip> only. Keep the file out of the
# tree (it lists the values being scrubbed). The tip tree must come out
# byte-identical (G1a/G1b): only history-only values may be listed. G8 then
# checks that no listed literal survives in any commit's tree or message.

set -euo pipefail

prog=$(basename "$0")
die() { printf '%s: %s\n' "$prog" "$1" >&2; exit 1; }
usage() {
  cat >&2 <<'EOF'
usage: release_line_rebuild.sh --source <repo> --clone <dir> --base <rev> \
                               --tip <rev> --out <dir> [--branch <name>]

Re-author the .mailmap-listed stray identities over <base>..<tip>, with no
squash and no clustering, in a scratch clone. Writes <out>/GATES.txt.
EOF
}

SOURCE="" CLONE="" BASE="" TIP="" OUT="" BRANCH="release/v0.7.0" REPLACE=""

while [ $# -gt 0 ]; do
  case "$1" in
    --source) SOURCE="${2:-}"; shift 2 ;;
    --clone)  CLONE="${2:-}";  shift 2 ;;
    --base)   BASE="${2:-}";   shift 2 ;;
    --tip)    TIP="${2:-}";    shift 2 ;;
    --out)    OUT="${2:-}";    shift 2 ;;
    --branch) BRANCH="${2:-}"; shift 2 ;;
    --replace-text) REPLACE="${2:-}"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) usage; die "unknown argument: $1" ;;
  esac
done

[ -n "$SOURCE" ] || { usage; die "--source is required"; }
[ -n "$CLONE" ]  || { usage; die "--clone is required"; }
[ -n "$BASE" ]   || { usage; die "--base is required"; }
[ -n "$TIP" ]    || { usage; die "--tip is required"; }
[ -n "$OUT" ]    || { usage; die "--out is required"; }

[ -d "$SOURCE" ]        || die "no such source repo directory: $SOURCE"
[ -d "$SOURCE/.git" ]   || die "$SOURCE is not a git repository"
[ -e "$CLONE" ]         && die "clone dir already exists (refusing to reuse): $CLONE"
if [ -n "$REPLACE" ]; then
  [ -f "$REPLACE" ] || die "no such --replace-text file: $REPLACE"
  REPLACE=$(cd "$(dirname "$REPLACE")" && pwd)/$(basename "$REPLACE")
fi

command -v git >/dev/null 2>&1 || die "git not found on PATH"
git filter-repo --version >/dev/null 2>&1 \
  || command -v git-filter-repo >/dev/null 2>&1 \
  || die "git filter-repo not found on PATH"

PYTHON=""
for cand in python python3 py; do
  if command -v "$cand" >/dev/null 2>&1; then PYTHON="$cand"; break; fi
done
[ -n "$PYTHON" ] || die "python not found (needed to normalize .mailmap)"

BASE_SHA=$(git -C "$SOURCE" rev-parse --verify "${BASE}^{commit}" 2>/dev/null) \
  || die "cannot resolve --base '$BASE' in the source repo"
TIP_SHA=$(git -C "$SOURCE" rev-parse --verify "${TIP}^{commit}" 2>/dev/null) \
  || die "cannot resolve --tip '$TIP' in the source repo"
git -C "$SOURCE" merge-base --is-ancestor "$BASE_SHA" "$TIP_SHA" \
  || die "--base $BASE_SHA is not an ancestor of --tip $TIP_SHA"

TIP_TREE=$(git -C "$SOURCE" rev-parse "${TIP_SHA}^{tree}")
BASE_TREE=$(git -C "$SOURCE" rev-parse "${BASE_SHA}^{tree}")
N_COMMITS=$(git -C "$SOURCE" rev-list --count "${BASE_SHA}..${TIP_SHA}")
N_MERGES=$(git -C "$SOURCE" rev-list --count --merges "${BASE_SHA}..${TIP_SHA}")
N_FIRST=$(git -C "$SOURCE" rev-list --first-parent --count "${BASE_SHA}..${TIP_SHA}")

mkdir -p "$OUT"
# filter-repo is run from inside the clone, so the mailmap path it is handed
# must be absolute; deriving it at runtime keeps the script itself portable.
OUT=$(cd "$OUT" && pwd)
GATES="$OUT/GATES.txt"
: > "$GATES"

rungate() { # rungate <label> <command string, echoed verbatim and run in sh>
  local label="$1" cmd="$2"
  { printf '\n--- %s ---\n$ %s\n' "$label" "$cmd"; sh -c "$cmd" 2>&1 \
      || printf '(command exited non-zero)\n'; } | tee -a "$GATES"
}

say() { printf '%s\n' "$*"; }

say "== pre-flight (source repo, read-only) =="
say "source  : $SOURCE"
say "base    : $BASE_SHA (tree $BASE_TREE) — never exported, never rewritten"
say "tip     : $TIP_SHA (tree $TIP_TREE)"
say "range   : $N_COMMITS commits, $N_MERGES merges, $N_FIRST first-parent commits"

# --------------------------------------------------------------- clone ------
# --no-local: filter-repo requires a freshly packed repo; a hardlinked /
# alternates-based local clone fails its fresh-clone sanity check.
say
say "== clone (--no-local) =="
git clone --no-local "$SOURCE" "$CLONE" 2>&1 | sed 's/^/  /'
# Mirror the source repo's convention: this clone must not be push-capable.
git -C "$CLONE" remote set-url --push origin no-push-local-only
rungate "G7a clone has no push-capable remote" "git -C '$CLONE' remote -v"

# Pair the result branch with an origin ref so filter-repo's fresh-clone check
# passes; that origin ref also keeps the OLD tip reachable for the gates.
git -C "$CLONE" update-ref "refs/remotes/origin/$BRANCH" "$TIP_SHA"
git -C "$CLONE" branch "$BRANCH" "$TIP_SHA"

# ------------------------------------------------- normalize .mailmap -------
MAILMAP_SRC="$OUT/mailmap-source.txt"
MAILMAP_MAP="$OUT/mailmap-normalized.map"
BAD_EMAILS="$OUT/stray-identity-emails.txt"
say
say "== .mailmap normalized to the plain two-identity form =="
git -C "$CLONE" show "${TIP_SHA}:./.mailmap" > "$MAILMAP_SRC" 2>/dev/null \
  || die "no .mailmap at $TIP_SHA"
"$PYTHON" - "$MAILMAP_SRC" "$MAILMAP_MAP" "$BAD_EMAILS" <<'PY'
import re, sys
src, dst, badf = sys.argv[1], sys.argv[2], sys.argv[3]
ident = re.compile(r'([^<>]*?)\s*<([^<>]*)>')
out, bad = [], []
for raw in open(src, encoding='utf-8'):
    line = re.sub(r'#.*', '', raw).strip()
    if not line:
        continue
    # Accept both syntaxes: git's canonical `<good name> <good email> <bad ...>`
    # and the legacy Mercurial '=' form (inert in git and filter-repo, D1144).
    line = line.replace('=', ' ')
    ids = [(n.strip(), e.strip()) for n, e in ident.findall(line)]
    if len(ids) < 2:
        continue                      # single-identity entry: nothing to fix
    (pn, pe), bads = ids[0], ids[1:]
    for bn, be in bads:
        out.append('%s <%s> %s <%s>' % (pn, pe, bn, be) if bn else '%s <%s> <%s>' % (pn, pe, be))
        bad.append(be)
if not out:
    sys.exit("no two-identity .mailmap entries found")
open(dst, 'w', encoding='utf-8').write('\n'.join(out) + '\n')
open(badf, 'w', encoding='utf-8').write('\n'.join(sorted(set(bad))) + '\n')
print('\n'.join(out))
PY
rungate "G7b identities in scope (from .mailmap, nothing hardcoded)" "cat '$MAILMAP_MAP'"

# ---------------------------------------------------------------- rewrite ---
say
say "== rewrite (export limited to $BASE_SHA..refs/heads/$BRANCH) =="
SCRUB_ARGS=()
if [ -n "$REPLACE" ]; then
  SCRUB_ARGS=(--replace-text "$REPLACE" --replace-message "$REPLACE")
  say "content scrub: $(grep -c '==>' "$REPLACE") replacement rule(s) on blobs + messages"
fi
( cd "$CLONE" && git filter-repo \
    --mailmap "$MAILMAP_MAP" \
    "${SCRUB_ARGS[@]}" \
    --partial \
    --refs "${BASE_SHA}..refs/heads/${BRANCH}" \
    --prune-empty never \
    --prune-degenerate never \
    --preserve-commit-hashes \
    --preserve-commit-encoding \
    --replace-refs delete-no-add ) 2>&1 | sed 's/^/  /'

NEW_TIP=$(git -C "$CLONE" rev-parse "refs/heads/$BRANCH")
COMMIT_MAP="$CLONE/.git/filter-repo/commit-map"
[ -f "$COMMIT_MAP" ] || die "filter-repo produced no commit-map"
CHANGED="$OUT/commit-map-changed.txt"
awk 'NR>1 && $1!=$2' "$COMMIT_MAP" > "$CHANGED"
say "new tip : $NEW_TIP"
say "shas changed: $(wc -l < "$CHANGED" | tr -d ' ') of $N_COMMITS in range"
say "changed-with-unchanged-parents commits (the rewrite's roots): $(grep -c . "$CLONE/.git/filter-repo/first-changed-commits" 2>/dev/null || echo 0)"
for c in $(awk '{print $1}' "$CLONE/.git/filter-repo/first-changed-commits" 2>/dev/null); do
  say "  root: $c -> $(grep -m1 "^$c" "$CHANGED" | awk '{print $2}')"
done
say "old->new mapping written to $CHANGED"

RANGE="${BASE_SHA}..${NEW_TIP}"
OLD_RANGE="${BASE_SHA}..${TIP_SHA}"

# ------------------------------------------------------------------ gates ---
say
say "== gates (also in $GATES) =="

rungate "G1a tip tree identical (old tip, new tip)" \
  "git -C '$CLONE' rev-parse '${TIP_SHA}^{tree}' '${NEW_TIP}^{tree}'"
rungate "G1b no content diff between old and new tip" \
  "git -C '$CLONE' diff --stat '$TIP_SHA' '$NEW_TIP'; echo 'rc='\$?"

rungate "G2a public base is an ancestor of the new tip" \
  "git -C '$CLONE' merge-base --is-ancestor '$BASE_SHA' '$NEW_TIP' && echo 'ancestor: OK'"
rungate "G2b base commit and its tree unchanged in the new line" \
  "git -C '$CLONE' rev-parse '$BASE_SHA' '${BASE_SHA}^{tree}'"

rungate "G3a author identity census (new range)" \
  "git -C '$CLONE' shortlog -sne '$RANGE'"
rungate "G3b committer identity census (new range)" \
  "git -C '$CLONE' log --format='%cn <%ce>' '$RANGE' | sort | uniq -c"

rungate "G4a structure preserved: commit / merge / first-parent counts, old then new" \
  "for r in '$OLD_RANGE' '$RANGE'; do echo \"range=\$r commits=\$(git -C '$CLONE' rev-list --count \$r) merges=\$(git -C '$CLONE' rev-list --count --merges \$r) firstparent=\$(git -C '$CLONE' rev-list --first-parent --count \$r)\"; done"
rungate "G4b every patch carried intact (patch-id multiset diff, empty = identical)" \
  "diff <(git -C '$CLONE' log -p --no-merges '$OLD_RANGE' | git patch-id --stable | awk '{print \$1}' | sort) <(git -C '$CLONE' log -p --no-merges '$RANGE' | git patch-id --stable | awk '{print \$1}' | sort) && echo 'patch-ids: identical'"

rungate "G5a all author+committer emails in the new range" \
  "git -C '$CLONE' log --format='%ae %ce' '$RANGE' | sort -u"
rungate "G5b no stray identity left in author or committer (no output = clean)" \
  "git -C '$CLONE' log --format='%ae %ce' '$RANGE' | tr ' ' '\n' | sort -u | grep -F -x -f '$BAD_EMAILS' && echo 'FAIL: stray identity present' || echo 'clean'"

if [ -n "$REPLACE" ]; then
  # Literal (non-regex) left-hand sides of the replacements file, for G8.
  LITS="$OUT/scrub-literals.txt"
  grep '==>' "$REPLACE" | grep -v '^regex:' | sed 's/==>.*//' | sed 's/^literal[:]//' > "$LITS"
  # Blobs already reachable from the public base were published with it and are
  # never exported by the range-limited rewrite; G8a counts only hits outside them.
  BASE_OBJS="$OUT/base-objects.txt"
  git -C "$CLONE" rev-list --objects "$BASE_SHA" | awk '{print $1}' | sort -u > "$BASE_OBJS"
  rungate "G8a no scrubbed literal in any NEW blob of the new range (hits outside the public base's objects; 0 = clean)"     "for c in \$(git -C '$CLONE' rev-list '$RANGE'); do git -C '$CLONE' grep -l -F -f '$LITS' \$c -- . 2>/dev/null | sed 's/^[0-9a-f]*://' | while read -r f; do git -C '$CLONE' rev-parse \"\$c:\$f\"; done; done | sort -u | comm -23 - '$BASE_OBJS' | wc -l"
  rungate "G8b no scrubbed literal in any commit message of the new range (0 = clean)"     "git -C '$CLONE' log --format=%B '$RANGE' | grep -c -F -f '$LITS' || true"
  rungate "G8c patches changed by the scrub (patch-ids only in the old range; expected > 0)"     "comm -23 <(git -C '$CLONE' log -p --no-merges '$OLD_RANGE' | git patch-id --stable | awk '{print \$1}' | sort) <(git -C '$CLONE' log -p --no-merges '$RANGE' | git patch-id --stable | awk '{print \$1}' | sort) | wc -l"
fi

rungate "G7c script hygiene (no absolute local paths, no identities in the script text)" \
  "grep -nE '[A-Za-z]:[\\\\/]|@[A-Za-z0-9.-]+\\.[A-Za-z]{2,}' '$0' || echo 'clean'"

say
say "== done =="
say "result branch in the clone: refs/heads/$BRANCH -> $NEW_TIP"
say "nothing was pushed; the clone has no push-capable remote."
say "determinism (G6): run this script again with a different --clone and --out"
say "  and compare the new tip sha; it must match $NEW_TIP."
