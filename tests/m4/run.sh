#!/usr/bin/env bash
# M4 acceptance in simulation: the engine's divider against integer arithmetic, random
# programs on the engine (1 and 4 cores) against the host, and the choice of the first failure
# when instances on several cores fail in the same tick. The benchmark is separate
# (tests/m4/bench.sh): it measures, it does not pass or fail on speed.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SIM=$ROOT/platform/verilator/build
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
echo "M4: the engine"
if out=$("$SIM/div_test" --count 200000 --seed 1); then ok "$out"; else bad "$out"; fi
for b in 1 2; do   # the radixes of a small FPGA's dividers (M6)
    if out=$("$SIM/div_test_b$b" --count 200000 --seed 2); then ok "$out (radix $((1 << b)))"; else bad "$out (radix $((1 << b)))"; fi
done
if out=$(python3 "$ROOT/tests/m4/engine_fuzz.py" "$SIM" --count "${STRACHEY_FUZZ:-300}" --mem-count "${STRACHEY_MEMFUZZ:-150}" --seed 5 --cores 1 4); then
    ok "$out"; else bad "$out"; fi
# the Tang Primer 20K's configuration (M6): one background unit, radix-2 dividers, small memories
if out=$(python3 "$ROOT/tests/m4/engine_fuzz.py" "$SIM" --count "${STRACHEY_FUZZ:-300}" --mem-count "${STRACHEY_MEMFUZZ:-150}" --seed 6 --cores tang20k); then
    ok "$out"; else bad "$out"; fi

# First failure across cores: the engine must report the lowest failing instance, with its
# value, exactly as the host does (M1's check compares the tick and lane only). u0 and u1 grow
# slowly, so the first failure comes from u2..u6, on several cores, often in the same tick.
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
{ echo 'proc acc(a: Int[0..7]) -> (s: Int[0..20]) {
  reg x: Int[0..20] = 0
  next x = narrow<Int[0..20]>(x + a)
  s = x
}
system top(a: Int[0..7], b: Int[0..7], c: Int[0..1]) -> (s: Int[0..20]) {'
  for i in 0 1 2 3 4 5 6; do case $i in 0|1) v=c;; 2|5) v=a;; *) v=b;; esac; echo "  inst u$i = acc($v)"; done
  echo '  s = u6.s
}'; } > "$T/nf.strachey"
"$ROOT/cpp/build/strachey" compile "$T/nf.strachey" -o "$T/nf.sti" >/dev/null
nd=0; nr=0
for sd in $(seq 1 12); do
    h=$("$ROOT/cpp/build/strachey" run "$T/nf.sti" --ticks 40 --lanes 3 --seed "$sd" | grep FAILED)
    for c in 1 4; do
        r=$("$SIM/engine_sim_$c" "$T/nf.sti" --ticks 40 --lanes 3 --seed "$sd" | grep FAILED)
        nr=$((nr + 1)); [ -n "$h" ] && [ "$h" = "$r" ] || nd=$((nd + 1))
    done
done
if ((nd == 0)); then ok "first failure across cores: $nr runs report the host's instance and value"
else bad "first failure across cores: $nd of $nr runs differ from the host"; fi

if ((fails)); then echo "M4 engine: $fails FAILED"; exit 1; fi
echo "M4 engine: all agree"
