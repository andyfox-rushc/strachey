#!/usr/bin/env bash
# M4 acceptance in simulation: the engine's divider against integer arithmetic, and random
# programs on the engine (1 and 4 cores) against the host. The benchmark is separate
# (tests/m4/bench.sh): it measures, it does not pass or fail on speed.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SIM=$ROOT/platform/verilator/build
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
echo "M4: the engine"
if out=$("$SIM/div_test" --count 200000 --seed 1); then ok "$out"; else bad "$out"; fi
if out=$(python3 "$ROOT/tests/m4/engine_fuzz.py" "$SIM" --count "${STRACHEY_FUZZ:-300}" --seed 5 --cores 1 4); then
    ok "$out"; else bad "$out"; fi
if ((fails)); then echo "M4 engine: $fails FAILED"; exit 1; fi
echo "M4 engine: all agree"
