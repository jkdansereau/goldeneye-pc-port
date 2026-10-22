#!/bin/sh
# Run a co-op host+client pair on a REMOTE Windows box over its own loopback,
# so game GPU load stays off the build/LLM machine. The games open on the
# remote's logged-on desktop through interactive scheduled tasks (an SSH-started
# process gets no desktop). Logs come back to <outdir>/host.log, client.log.
#
# Usage: sh tools_pc/remote_coop_pair.sh <ssh-host> <remote-dir> <stage> <frames> <outdir> [EXTRA=val ...]
#   <remote-dir>  Windows path holding the DLLs + data/ (ROM, sidecars), e.g. C:/Users/<u>/ge007coop
#   EXTRA         extra env for BOTH instances, e.g. GE_NETHASH=30 GE_NETCOOPDMG=1
# The local build-pc-online exe is copied over first. Games quit via
# GE_QUITFRAME; the script never kills a game, it reports a timeout instead.
set -e
[ $# -ge 5 ] || { echo "usage: $0 <ssh-host> <remote-dir> <stage> <frames> <outdir> [EXTRA=val ...]" >&2; exit 2; }
H=$1; RD=$2; ST=$3; FR=$4; OUT=$5; shift 5
cd "$(dirname "$0")/.."
mkdir -p "$OUT"
RDW=$(printf '%s' "$RD" | tr '/' '\\')
EXE=build-pc-online/ge007.x86_64.exe
[ -f "$EXE" ] || { echo "no $EXE" >&2; exit 2; }
scp -q "$EXE" "$H:$RD/ge007.x86_64.exe"

mk() {   # mk <name> <env lines...>: write <name>.cmd locally (CRLF) and copy it
    n=$1; shift
    {
        echo "@echo off"
        echo "cd /d $RDW"
        for kv in "$@"; do echo "set $kv"; done
        echo "ge007.x86_64.exe 2> data\\$n.log"
    } | sed 's/$/\r/' > "$OUT/$n.cmd"
    scp -q "$OUT/$n.cmd" "$H:$RD/$n.cmd"
    ssh "$H" "schtasks /Create /F /TN ge007$n /TR $RDW\\$n.cmd /SC ONCE /ST 23:59 /IT" >/dev/null
}
mk host GE_QUITFRAME=$FR GE_NETCOOP=$ST GE_NETCOOPDIFF=0 GE_NETUI_HOST=1 GE_NETUI_START=$ST \
    GE_NET_NAME=HostBond GE_WINRECT=20,40,800,600 "$@"
mk client GE_QUITFRAME=$FR GE_NETUI_JOIN=127.0.0.1 GE_NET_NAME=ClientPartner \
    GE_WINRECT=840,40,800,600 "$@"
ssh "$H" "schtasks /Run /TN ge007host" >/dev/null
sleep 3
ssh "$H" "schtasks /Run /TN ge007client" >/dev/null

deadline=$(( $(date +%s) + FR / 20 + 120 ))   # frames at >= 20 fps + load slack
sleep 10
while ssh "$H" "tasklist" 2>/dev/null | grep -qi ge007; do
    if [ "$(date +%s)" -ge "$deadline" ]; then
        echo "REMOTE_PAIR TIMEOUT: games still running on $H (not killed)"
        break
    fi
    sleep 5
done
scp -q "$H:$RD/data/host.log" "$OUT/host.log" || true
scp -q "$H:$RD/data/client.log" "$OUT/client.log" || true
for s in host client; do
    printf '%s: %s lines, stage=%s\n' "$s" "$(wc -l < "$OUT/$s.log" 2>/dev/null || echo 0)" \
        "$(grep -o 'netcoop: stage [0-9]* setup file [^ ]*' "$OUT/$s.log" 2>/dev/null | head -1)"
done
echo "REMOTE_PAIR_DONE out=$OUT"
