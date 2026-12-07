#!/bin/sh
# Build the portable host (build64) and run it once; prints the end of its log.
#   tools/port_iter.sh [seconds] [-- game args]
cd "$(dirname "$0")/.." || exit 1
export PATH=/c/msys64/clang64/bin:$PATH
secs=${1:-30}
ninja -C build64 -j"${J:-8}" 2>&1 | grep -E "error|warning: " | head -30
[ -f build64/wa_port.exe ] || exit 1
# Tests run beside whatever the user is doing: never take the focus.
export SDL_WINDOW_ACTIVATE_WHEN_SHOWN=0 WA_KEEP_FOCUS=1 WA_MUTE=${WA_MUTE:-1}
timeout "$secs" build64/wa_port.exe --data build64/data > build64/run_out.txt 2>&1
echo "exit $?"
tail -n "${TAIL:-6}" build64/data/port_log.txt
