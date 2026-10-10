#!/usr/bin/env bash
# record_demos.sh -- guided recording session for the demo harness
# (tools_pc/demobatch.sh). Walks the standard demo set one level at a time:
# shows what to play, records with levelbench.sh --record, then asks
# keep / redo / skip. Pad only: mouse input is not recorded.
#
#   record_demos.sh --dir <game dir> [--secs N] [--only dam,statue] [--force]
#     --dir GAMEDIR  game dir holding the exe and data/ (required)
#     --secs N       length of each recording (default 90; the game quits itself)
#     --only a,b     record just these entries (names from the list below)
#     --force        re-record entries that already have a demo
#
# Demos land in <game dir>/demos/<name>.demo (+ .meta). They are personal
# input recordings: gitignored, never committed. Existing demos are skipped
# unless --force, so an interrupted session can simply be re-run.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
DIR=; SECS=90; ONLY=; FORCE=0
while [ $# -gt 0 ]; do
    case $1 in
        --dir) DIR=$2; shift 2;;
        --secs) SECS=$2; shift 2;;
        --only) ONLY=$2; shift 2;;
        --force) FORCE=1; shift;;
        -h|--help) sed -n 2,16p "$0"; exit 0;;
        *) echo "unknown option $1" >&2; exit 2;;
    esac
done
[ -n "$DIR" ] && [ -d "$DIR" ] || { echo "usage: $0 --dir <game dir> [--secs N]" >&2; exit 2; }
mkdir -p "$DIR/demos"

# name | level | what to do
LIST=(
"dam|dam|Fight along the dam road and the first guard towers; do NOT go through the gate (a missed gate soft-locks replays)."
"facility|facility|Vent drop, toilets, then fight down the first corridors (lots of guards, doors)."
"archives|archives|Get akimbo / rockets if you can and fire rockets near your feet and at walls (D545 re-check)."
"statue|statue|Head out across the park toward the statue; shoot guards at distance (far textures, fog)."
"jungle|jungle|Move along the jungle path; turn and strafe a lot (outdoor motion, interpolation feel)."
"cradle|cradle|Cross the catwalks, fight on them; look down/around the platforms."
)

echo "Guided demo recording: ${#LIST[@]} levels, ${SECS}s each, into $DIR/demos"
echo "Pad only. Skip the intro with a button. No pause, no F10. The game quits by itself."
for e in "${LIST[@]}"; do
    IFS='|' read -r name lvl what <<< "$e"
    if [ -n "$ONLY" ]; then case ",$ONLY," in *",$name,"*) ;; *) continue;; esac; fi
    demo="demos/$name.demo"
    # Recorded = has its .meta and >= 80% of the expected reads (~60/s);
    # shorter ones were cut off and get re-recorded.
    reads=$(wc -l < "$DIR/$demo" 2>/dev/null || echo 0)
    if [ -f "$DIR/$demo.meta" ] && [ "$reads" -ge $((SECS * 48)) ] && [ "$FORCE" = 0 ]; then
        echo; echo "== $name: already recorded (use --force to redo), skipping"; continue
    fi
    while :; do
        echo; echo "== $name ($lvl): $what"
        read -r -p "   Enter = record, s = skip, q = quit: " a
        case $a in s|S) break;; q|Q) echo "stopped"; exit 0;; esac
        bash "$HERE/levelbench.sh" --dir "$DIR" --secs "$SECS" \
            --out "$DIR/levelbench/rec-$name" --record "$demo" "$lvl" > /dev/null 2>&1
        moves=$(awk '$1 != 0 || $2 != 0 || $3 != 0' "$DIR/$demo" 2>/dev/null | wc -l)
        crash=; [ -f "$DIR/levelbench/rec-$name/ge007.crash.log" ] && crash=" (CRASH LOG - keep it for me)"
        echo "   recorded: $(wc -l < "$DIR/$demo" 2>/dev/null || echo 0) reads, $moves with input$crash"
        [ "$moves" -gt 0 ] || echo "   !! no pad input captured - is the pad connected?"
        read -r -p "   k = keep, r = redo: " a
        case $a in r|R) rm -f "$DIR/$demo" "$DIR/$demo.meta"; continue;; *) break;; esac
    done
done
echo; echo "Done. Demos:"; ls -1 "$DIR/demos"/*.demo 2>/dev/null
