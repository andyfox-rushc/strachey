#!/usr/bin/env bash
# M3: the C++ front end against the prototype's (the oracle), docs/plan.md M3.
#
#  1. Every example and every source the prototype's unit tests elaborate: the C++ graph
#     text is byte-identical, or both reject the source with the same message.
#  2. Random programs (tests/m3/fuzz.py): the same, for well- and ill-typed programs.
#  3. Runs straight from .strachey sources give Strachey 0.1's golden checksums.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
PROTO=$ROOT/strachey-0.1
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()   { printf '  ok    %s\n' "$1"; }
bad()  { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
py()   { (cd "$PROTO" && python3 -m strachey "$@"); }
sum()  { grep -o 'checksum [0-9a-f]*' | head -1; }

python3 "$PROTO/examples/gen_ring.py" 64 4 > "$T/ring.strachey"
EXAMPLES=("$PROTO"/examples/*.strachey "$ROOT"/examples/*.strachey "$ROOT"/firmware/*.strachey
          "$ROOT"/tests/m1/*.strachey "$ROOT"/tests/m2/*.strachey "$T/ring.strachey")

echo "M3: C++ front end = prototype, on the examples"
n=0; beyond=
for src in "${EXAMPLES[@]}"; do
    [ -f "$src" ] || continue
    ex=$(basename "$src" .strachey)
    # memories (M3) are beyond the prototype: tests/m3/mem.sh checks them against a model
    if grep -qE '^[[:space:]]*mem[[:space:]]|Bits\[' "$src"; then beyond="$beyond $ex"; continue; fi
    py compile "$src" -o "$T/$ex.py.sg" >/dev/null 2>&1 || { bad "$ex: the prototype rejects it"; continue; }
    if "$B" sg "$src" > "$T/$ex.cc.sg" 2>"$T/$ex.err" && cmp -s "$T/$ex.py.sg" "$T/$ex.cc.sg"; then
        n=$((n + 1))
    else
        bad "$ex: graphs differ ($(head -c 200 "$T/$ex.err"))"
    fi
done
ok "$n examples: byte-identical graphs${beyond:+ (beyond the prototype, see mem.sh and bits.sh:$beyond)}"

echo "M3: on the prototype's test corpus"
python3 "$ROOT/tests/m3/collect.py" "$T/corpus" >/dev/null || bad "prototype unit tests failed"
same=0; errs=0
for f in "$T"/corpus/*.strachey; do
    b=${f%.strachey}
    top=(); [ -f "$b.top" ] && top=(--top "$(cat "$b.top")")
    out=$("$B" sg "$f" "${top[@]}" 2>&1); rc=$?
    if [ -f "$b.sg" ]; then
        if [ $rc = 0 ] && [ "$out" = "$(cat "$b.sg")" ]; then same=$((same + 1)); else bad "$(basename "$b"): graph differs"; fi
    else
        if [ $rc != 0 ] && [ "${out#strachey: }" = "$(cat "$b.err")" ]; then errs=$((errs + 1))
        else bad "$(basename "$b"): prototype says '$(cat "$b.err")', C++ says '$out'"; fi
    fi
done
ok "$same graphs identical, $errs rejections with the same message"

echo "M3: on random programs"
if out=$(python3 "$ROOT/tests/m3/fuzz.py" "$B" --count "${STRACHEY_FUZZ:-1000}" --seed 7); then ok "$out"
else bad "$out"; fi

echo "M3: runs from source = Strachey 0.1's golden checksums"
for src in "$PROTO"/examples/*.strachey "$ROOT/examples/mac.strachey" "$ROOT/examples/machines.strachey" "$T/ring.strachey"; do
    ex=$(basename "$src" .strachey)
    "$B" compile "$src" -o "$T/$ex.sti" >/dev/null || { bad "$ex: compile"; continue; }
    for args in "--ticks 500 --seed 1" "--ticks 200 --lanes 3 --seed 9"; do
        ref=$(py sim "$src" $args | sum)
        got=$("$B" run "$T/$ex.sti" $args --threads 4 | sum)
        if [[ -n "$ref" && "$ref" == "$got" ]]; then ok "$ex [$args] $ref"
        else bad "$ex [$args] prototype '$ref', C++ from source '$got'"; fi
    done
done

if [ $fails = 0 ]; then echo "M3 front end: all agree"; else echo "M3 front end: $fails FAILED"; exit 1; fi
