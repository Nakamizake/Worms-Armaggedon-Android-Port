#!/usr/bin/env bash
# Boot the recompiled game for N seconds and stop it.
# Usage: tools/run.sh <secs> <tag> [game args...]   -> log in local/<tag>_err.txt
# Stops only the instance this script started (by its Windows PID), never
# other wa_recomp.exe or WA.exe processes. Don't edit this file while it runs.
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SECS="${1:-20}"
TAG="${2:-run}"
LOG="$ROOT/local/${TAG}_err.txt"
EXE="$ROOT/build32/wa_recomp.exe"

shift 2 || true
"$EXE" "$@" > "$ROOT/local/${TAG}_out.txt" 2> "$LOG" &
BPID=$!
WPID=$(cat /proc/$BPID/winpid 2>/dev/null || echo "")
echo "started $TAG (winpid $WPID), $SECS s"
for ((i = 0; i < SECS; i++)); do
    sleep 1
    kill -0 "$BPID" 2>/dev/null || { echo "exited after ${i}s"; break; }
done
if kill -0 "$BPID" 2>/dev/null; then
    [ -n "$WPID" ] && taskkill //PID "$WPID" //T //F > /dev/null 2>&1
    kill "$BPID" 2>/dev/null
    echo "stopped after ${SECS}s"
fi
wait "$BPID" 2>/dev/null
echo "exit code $?"
echo "--- $LOG (tail)"
tail -25 "$LOG"
