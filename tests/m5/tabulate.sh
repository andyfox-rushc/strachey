#!/usr/bin/env bash
# M5: logic decomposition into tables (`strachey tabulate`, cpp/src/tabulate.cpp). A cone of
# nodes over a few small leaves becomes one table read, indexed by the leaves in mixed radix;
# a cone over too large a domain is split by an Ashenhurst-Curtis decomposition. Lean proves the
# index and the split exact (formal/Strachey/Tabulate.lean). Here:
#   * the M2 controllers (traffic, machines), tabulated, are proved equal to the symbolic
#     originals: Z3 proves a miter (both side by side, registers and outputs equal at every
#     tick) by 1-induction;
#   * they give the originals' checksums on every executor, from one image each;
#   * every example, tabulated, gives its original checksum (with run-time type checks);
#   * the thermostat's next mode, over 5120 points, is split by Curtis into tables of 256 and
#     100 words (the temperature matters only through its band: column multiplicity 5).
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

echo "M5: the M2 controllers, tabulated, equal the originals (Z3)"
for spec in "$PROTO/traffic.strachey:junction" "$ROOT/examples/machines.strachey:door" "$ROOT/examples/machines.strachey:six"; do
    src=${spec%%:*} p=${spec##*:}
    "$B" tabulate "$src" --miter "$p" -o "$T/m.sg" 2> "$T/rep.txt" >/dev/null
    "$B" compile "$T/m.sg" -o "$T/m.sti" >/dev/null
    r=$("$B" prove "$T/m.sti" --induction 1 2>&1 | tail -1)
    line=$(grep "^proc $p:" "$T/rep.txt")
    [[ "$r" == *PROVED* && -n "$line" ]] && ok "$p: ${line#proc $p: }; ${r#*: }" || bad "$p: '$r' '$line'"
done

echo "M5: the same checksums on every executor"
args="--ticks 2000 --lanes 3 --seed 7"
for src in "$PROTO/traffic.strachey" "$ROOT/examples/machines.strachey"; do
    n=$(basename "$src" .strachey)
    "$B" compile "$src" -o "$T/a.sti" >/dev/null
    "$B" compile "$src" --tabulate -o "$T/b.sti" >/dev/null 2>&1
    ref=$("$B" run "$T/a.sti" $args | sum)
    got=("host:$("$B" run "$T/b.sti" $args --check | sum)" "lean:$("$ORACLE" "$T/b.sti" $args | sum)")
    for k in 1 4; do got+=("rtl$k:$("$SIM/engine_sim_$k" "$T/b.sti" $args 2>&1 | sum)"); done
    all=1
    for g in "${got[@]}"; do [[ "${g#*:}" == "$ref" ]] || all=0; done
    [[ $all == 1 && "$ref" == checksum* ]] && ok "$n: tabulated = original on host, lean, rtl1, rtl4 ($ref)" ||
        bad "$n: original '$ref', tabulated ${got[*]}"
done

echo "M5: every example, tabulated"
args="--ticks 400 --lanes 2 --seed 5"
n=0 tabs=0
for src in "$PROTO"/*.strachey "$ROOT"/examples/*.strachey; do
    "$B" compile "$src" -o "$T/a.sti" >/dev/null 2>&1 || continue
    "$B" compile "$src" --tabulate -o "$T/b.sti" 2> "$T/rep.txt" >/dev/null || { bad "$(basename "$src"): tabulate failed"; continue; }
    a=$("$B" run "$T/a.sti" $args | sum) b=$("$B" run "$T/b.sti" $args --check | sum)
    n=$((n + 1)); tabs=$((tabs + $(grep -c '^  %' "$T/rep.txt")))
    [[ "$a" == "$b" ]] || bad "$(basename "$src"): original '$a', tabulated '$b'"
done
((fails)) || ok "$n examples, $tabs cones tabulated: the original checksums"

echo "M5: Ashenhurst-Curtis"
"$B" tabulate "$ROOT/examples/thermostat.strachey" --miter thermostat -o "$T/m.sg" 2> "$T/rep.txt" >/dev/null
"$B" compile "$T/m.sg" -o "$T/m.sti" >/dev/null
r=$("$B" prove "$T/m.sti" --induction 1 2>&1 | tail -1)
c=$(grep -m1 'Curtis' "$T/rep.txt")
[[ "$r" == *PROVED* && "$c" == *"bound set {temp}, column multiplicity 5, 256 + 100 words"* ]] &&
    ok "thermostat:${c#*)}; ${r#*: }" || bad "thermostat: '$c', '$r'"
"$B" compile "$ROOT/examples/thermostat.strachey" -o "$T/a.sti" >/dev/null
"$B" compile "$ROOT/examples/thermostat.strachey" --tabulate -o "$T/b.sti" >/dev/null 2>&1
args="--ticks 2000 --lanes 3 --seed 7"
ref=$("$B" run "$T/a.sti" $args | sum)
got="$("$ORACLE" "$T/b.sti" $args | sum) $("$SIM/engine_sim_4" "$T/b.sti" $args 2>&1 | sum)"
[[ "$got" == "$ref $ref" ]] && ok "thermostats (4 instances, one copy of each table): lean, rtl4 = original ($ref)" ||
    bad "thermostats: original '$ref', tabulated '$got'"

if ((fails)); then echo "M5 tabulate: $fails FAILED"; exit 1; fi
echo "M5 tabulate: all agree"
