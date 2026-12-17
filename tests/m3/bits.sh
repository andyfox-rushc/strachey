#!/usr/bin/env bash
# M3: Bits[n] (docs/plan.md M3). examples/bits.strachey against Python's own bit operators
# (tests/m3/bits_ref.py), random expression trees (tests/m3/bits_fuzz.py) and static errors.
# tests/m1/executors.sh runs the same image on every executor.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
sum() { grep -o 'checksum [0-9a-f]*' | head -1; }

echo "M3: Bits[n] = Python's bit operators"
"$B" compile "$ROOT/examples/bits.strachey" -o "$T/bits.sti" >/dev/null || bad "bits: compile"
for a in "1000 2 1" "2000 3 5"; do
    set -- $a
    want=$(python3 "$ROOT/tests/m3/bits_ref.py" "$1" "$2" "$3")
    got=$("$B" run "$T/bits.sti" --ticks "$1" --lanes "$2" --seed "$3" --check | sum)
    if [[ -n "$got" && "$got" == "$want" ]]; then ok "bits [ticks $1 lanes $2 seed $3] $got"
    else bad "bits [ticks $1 lanes $2 seed $3] model '$want', C++ '$got'"; fi
done
if out=$(python3 "$ROOT/tests/m3/bits_fuzz.py" "$B" --count "${STRACHEY_FUZZ_BITS:-300}" --seed 2); then ok "$out"
else bad "$out"; fi

echo "M3: Bits[n] is checked statically"
reject() {   # $1 what, $2 expected message fragment, $3 output expression
    printf 'proc p(x: Bits[8], y: Bits[4], i: Int[0..9]) -> (o: Bits[8]) {\n  o = %s\n}\n' "$3" > "$T/r.strachey"
    out=$("$B" sg "$T/r.strachey" 2>&1)
    if [ $? != 0 ] && grep -qF "$2" <<<"$out"; then ok "$1: ${out#strachey: }"; else bad "$1: '$out'"; fi
}
reject "widths differ" "one width" "x & y"
reject "slice out of range" "not a slice of Bits[8]" "cat(x[9..2], y)"
reject "bit index may be out of range" "may lie outside 0..7" "if x[i] then x else y"
reject "bit operator on an Int" "needs a Bits[n] operand" "wrap<Bits[8]>(~(i + 1))"
reject "too wide" "wider than 48 bits" "wrap<Bits[8]>(val(cat(cat(cat(cat(cat(cat(x, x), x), x), x), x), x)))"

if [ $fails = 0 ]; then echo "M3 Bits: all agree"; else echo "M3 Bits: $fails FAILED"; exit 1; fi
