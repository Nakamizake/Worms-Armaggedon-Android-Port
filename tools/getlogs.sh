#!/usr/bin/env bash
# Run "<exe> /getlog <replay>" for every *.WAgame in a folder. The game writes
# <replay>.log next to each replay; tools/cmplogs.sh compares two folders.
# Usage: tools/getlogs.sh <exe> <replay dir> [timeout secs, default 120]
#   recomp:   tools/getlogs.sh build32/wa_recomp.exe local/replays/rec
#   original: tools/getlogs.sh "/c/.../Worms Armageddon/WA.exe" local/replays/orig
# Stops only the process it started. SteamAppId is set as Steam would, so the
# original does not ask Steam to relaunch it.
set -u
EXE="$1"; DIR="$2"; T="${3:-120}"
export SteamAppId=217200 SteamGameId=217200
export MSYS2_ARG_CONV_EXCL='*'
for r in "$DIR"/*.WAgame; do
    w=$(cygpath -w "$(cd "$(dirname "$r")" && pwd)/$(basename "$r")")
    rm -f "${r%.WAgame}.log"
    start=$(date +%s)
    "$EXE" /getlog "$w" > /dev/null 2>&1 &
    BPID=$!
    WPID=$(cat /proc/$BPID/winpid 2>/dev/null || echo "")
    # When done the game shows "log file extracted" and waits for OK; once the
    # log exists and stops growing, close it instead of leaving the box up.
    last=-1; same=0; status=""
    for ((i = 0; i < T * 2; i++)); do
        kill -0 "$BPID" 2>/dev/null || break
        if [ -f "${r%.WAgame}.log" ]; then
            size=$(stat -c %s "${r%.WAgame}.log")
            if [ "$size" = "$last" ]; then same=$((same + 1)); else same=0; fi
            if [ "$same" -ge 3 ]; then
                [ -n "$WPID" ] && taskkill //PID "$WPID" //T //F > /dev/null 2>&1
                kill "$BPID" 2>/dev/null; wait "$BPID" 2>/dev/null
                status="done"; break
            fi
            last=$size
        fi
        sleep 0.5
    done
    if [ -n "$status" ]; then
        :
    elif kill -0 "$BPID" 2>/dev/null; then
        [ -n "$WPID" ] && taskkill //PID "$WPID" //T //F > /dev/null 2>&1
        kill "$BPID" 2>/dev/null
        status="TIMEOUT"
    else
        wait "$BPID"; status="exit $?"
    fi
    if [ -f "${r%.WAgame}.log" ]; then out="log $(wc -l < "${r%.WAgame}.log") lines"; else out="NO LOG"; fi
    echo "$(basename "$r"): $status, $(( $(date +%s) - start )) s, $out"
done
