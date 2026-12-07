#!/usr/bin/env bash
# Compare the replay logs two tools/getlogs.sh runs wrote (recomp vs original).
# Usage: tools/cmplogs.sh local/replays/rec local/replays/orig
# Exit status 1 if any log differs or is missing on either side.
set -u
A="$1"; B="$2"; bad=0
for f in "$A"/*.log; do
    b=$(basename "$f")
    if [ ! -f "$B/$b" ]; then echo "MISSING $b"; bad=1
    elif cmp -s "$f" "$B/$b"; then echo "SAME    $b"
    else echo "DIFF    $b"; diff "$f" "$B/$b" | head -10; bad=1; fi
done
exit $bad
