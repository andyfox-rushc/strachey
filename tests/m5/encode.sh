#!/usr/bin/env bash
# M5: state assignment (`strachey encode`, cpp/src/encode.cpp). Each enum register gets the code
# whose next-state and output bits, minimised as sums of products, have the fewest literals
# (candidates: binary, Gray, one-hot, and the assignments that best embed symbolic
# minimisation's face constraints). Lean proves any code with a decoder sound
# (formal/Strachey/Encode.lean, `encode_outputs`). Here:
#   * the M2 controllers get codes with fewer literals than binary, or keep binary;
#   * each encoded process, whatever code is forced, is proved equal to the original by Z3
#     (a miter comparing the registers through the decoding table);
#   * encoded, and encoded then tabulated, the designs give the originals' checksums on every
#     executor; every example does, encoded and tabulated.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
ORACLE=$ROOT/formal/.lake/build/bin/strachey-oracle
SIM=$ROOT/platform/verilator/build
PROTO=$ROOT/strachey-0.1/examples
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
sum() { grep -o 'checksum [0-9a-f]*\|FAILED at tick [0-9]* lane [0-9]*' | head -1; }

echo "M5: codes chosen by two-level minimisation"
for spec in "$PROTO/traffic.strachey:junction.phase:faces" "$ROOT/examples/machines.strachey:door.state:faces" \
            "$ROOT/examples/machines.strachey:six.state:binary"; do
    IFS=: read -r src reg want <<<"$spec"
    line=$("$B" encode "$src" -o /dev/null 2>&1 | grep "^$reg ")
    bin=$(sed -E 's/.* binary ([0-9]+) .*/\1/' <<<"$line")
    chosen=$(sed -E 's/.*literals; ([a-z]+)[0-9]* \[.*/\1/' <<<"$line")
    lits=$(grep -oE " $(sed -E 's/.*literals; ([a-z0-9]+) \[.*/\1/' <<<"$line") [0-9]+" <<<"$line" | head -1 | awk '{print $2}')
    if [[ "$chosen" == "$want" && -n "$bin" && "$lits" -le "$bin" ]]; then
        ok "$reg: $chosen, $lits literals (binary $bin): ${line##*literals; }"
    else bad "$reg: wanted $want, got '$line'"; fi
done

echo "M5: encoded processes equal the originals (Z3)"
for spec in "$PROTO/traffic.strachey:junction" "$ROOT/examples/machines.strachey:door" "$ROOT/examples/machines.strachey:six"; do
    src=${spec%%:*} p=${spec##*:}
    for as in "" onehot gray; do
        "$B" encode "$src" ${as:+--as $as} --miter "$p" -o "$T/m.sg" 2>/dev/null >/dev/null
        "$B" compile "$T/m.sg" -o "$T/m.sti" >/dev/null
        r=$("$B" prove "$T/m.sti" --induction 1 2>&1 | tail -1)
        [[ "$r" == *PROVED* ]] && ok "$p${as:+ as $as}: ${r#*: }" || bad "$p ${as:-chosen}: '$r'"
    done
done

echo "M5: the same checksums on every executor"
args="--ticks 2000 --lanes 3 --seed 11"
for src in "$PROTO/traffic.strachey" "$ROOT/examples/machines.strachey"; do
    n=$(basename "$src" .strachey)
    "$B" compile "$src" -o "$T/a.sti" >/dev/null
    ref=$("$B" run "$T/a.sti" $args | sum)
    for flags in "--encode" "--encode --tabulate"; do
        "$B" compile "$src" $flags -o "$T/b.sti" >/dev/null 2>&1
        got=("host:$("$B" run "$T/b.sti" $args --check | sum)" "lean:$("$ORACLE" "$T/b.sti" $args | sum)")
        for k in 1 4; do got+=("rtl$k:$("$SIM/engine_sim_$k" "$T/b.sti" $args 2>&1 | sum)"); done
        all=1
        for g in "${got[@]}"; do [[ "${g#*:}" == "$ref" ]] || all=0; done
        [[ $all == 1 && "$ref" == checksum* ]] && ok "$n $flags: = original on host, lean, rtl1, rtl4 ($ref)" ||
            bad "$n $flags: original '$ref', got ${got[*]}"
    done
done
args="--ticks 400 --lanes 2 --seed 5"
n=0
for src in "$PROTO"/*.strachey "$ROOT"/examples/*.strachey; do
    "$B" compile "$src" -o "$T/a.sti" >/dev/null 2>&1 || continue
    "$B" compile "$src" --encode --tabulate -o "$T/b.sti" >/dev/null 2>&1 || { bad "$(basename "$src"): failed"; continue; }
    a=$("$B" run "$T/a.sti" $args | sum) b=$("$B" run "$T/b.sti" $args --check | sum)
    n=$((n + 1))
    [[ "$a" == "$b" ]] || bad "$(basename "$src"): original '$a', encoded and tabulated '$b'"
done
((fails)) || ok "$n examples, encoded and tabulated: the original checksums"

if ((fails)); then echo "M5 encode: $fails FAILED"; exit 1; fi
echo "M5 encode: all agree"
