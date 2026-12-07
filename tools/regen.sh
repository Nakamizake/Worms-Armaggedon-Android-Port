#!/usr/bin/env bash
# Regenerate the lifted C code from local/game/WA.exe with xboxrecomp (+ PE front end).
# Steps: analysis json -> disasm (code sections + seeds) -> func_id -> abi_analysis -> recomp.
# Usage: tools/regen.sh            (from the repo root, Git Bash). Logs go to local/regen_*.txt.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PY="${PY:-/c/msys64/clang64/bin/python3}"
EXE="$ROOT/local/game/WA.exe"
cd "$ROOT/lib/xboxrecomp"

SEEDS=()
for s in "$ROOT"/config/seed_*.json; do
    [ -f "$s" ] && SEEDS+=(--seed-functions "$s")
done

echo "== analysis json"
"$PY" -c "import sys; from tools.xbe_parser.xbe_parser import XBEParser, export_json; export_json(XBEParser(sys.argv[1]).parse(), sys.argv[2])" \
    "$EXE" "$ROOT/local/game/WA_analysis.json" > "$ROOT/local/regen_parse.txt" 2>&1

echo "== disasm"
"$PY" -m tools.disasm "$EXE" --force "${SEEDS[@]}" > "$ROOT/local/regen_disasm.txt" 2>&1
grep -E "functions|Elapsed" "$ROOT/local/regen_disasm.txt" | tail -3 || true
echo "== func_id"
"$PY" -m tools.func_id "$EXE" > "$ROOT/local/regen_funcid.txt" 2>&1
echo "== abi_analysis"
"$PY" -m tools.abi_analysis "$EXE" > "$ROOT/local/regen_abi.txt" 2>&1
tail -1 "$ROOT/local/regen_abi.txt"
echo "== recomp"
mkdir -p "$ROOT/src/recomp/gen"
rm -f "$ROOT"/src/recomp/gen/*.c
"$PY" -m tools.recomp "$EXE" --all --split 250 --gen-dir "$ROOT/src/recomp/gen" --manual-functions "$ROOT/config/manual_functions.json" > "$ROOT/local/regen_recomp.txt" 2>&1
"$PY" -c "import json;s=json.load(open('tools/recomp/output/summary.json'));print('translated',s['translated'],'failed',s['failed'],'unresolved',s['unresolved_stubs'])"
