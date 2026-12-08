#!/usr/bin/env bash
# Replay logs from the portable host: copies every *.WAgame of a folder into the
# game's overlay (C:\WA\PortReplays), runs "wa_port.exe -- /getlog <replay>"
# for each, and copies the <replay>.log the game writes back next to the
# replay in <out dir>. Compare with tools/cmplogs.sh <out dir> local/replays/orig.
# Usage: tools/port_getlogs.sh <replay dir> <out dir> [timeout secs, default 180]
# Stops only the process it started. Runs muted (WA_MUTE=1).
set -u
cd "$(dirname "$0")/.." || exit 1
SRC="$1"; OUT="$2"; T="${3:-180}"
DATA=build64/data
OV="$DATA/c/WA/PortReplays"
export MSYS2_ARG_CONV_EXCL='*' WA_MUTE=1 SDL_WINDOW_ACTIVATE_WHEN_SHOWN=0 WA_KEEP_FOCUS=1
mkdir -p "$OV" "$OUT"
for r in "$SRC"/*.WAgame; do
    b=$(basename "$r")
    log="$OV/${b%.WAgame}.log"
    cp "$r" "$OV/$b"
    rm -f "$log"
    start=$(date +%s)
    build64/wa_port.exe --data "$DATA" -- /getlog "C:\\WA\\PortReplays\\$b" > /dev/null 2>&1 &
    BPID=$!
    status=""
    # The game exits after the "log extracted" message; if it lingers once the
    # log stops growing, stop it.
    last=-1; same=0
    for ((i = 0; i < T * 2; i++)); do
        kill -0 "$BPID" 2>/dev/null || break
        if [ -f "$log" ]; then
            size=$(stat -c %s "$log")
            if [ "$size" = "$last" ]; then same=$((same + 1)); else same=0; fi
            if [ "$same" -ge 60 ]; then kill "$BPID" 2>/dev/null; wait "$BPID" 2>/dev/null; status="done (stopped)"; break; fi
            last=$size
        fi
        sleep 0.5
    done
    if [ -z "$status" ]; then
        if kill -0 "$BPID" 2>/dev/null; then kill "$BPID" 2>/dev/null; wait "$BPID" 2>/dev/null; status="TIMEOUT"
        else wait "$BPID"; status="exit $?"; fi
    fi
    cp "$DATA/port_log.txt" "$OUT/${b%.WAgame}.port_log.txt"
    if [ -f "$log" ]; then cp "$log" "$OUT/"; out="log $(wc -l < "$log") lines"; else out="NO LOG"; fi
    echo "$b: $status, $(( $(date +%s) - start )) s, $out"
done
