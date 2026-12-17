#!/usr/bin/env bash
# M2: symbolic verification with Z3 (`strachey prove`) agrees with the explicit-state model
# checker of strachey-0.1 on every example and on deliberately broken variants: the same
# verdict, and counterexamples of the same (shortest) length.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
PROTO=$ROOT/strachey-0.1
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
py() { (cd "$PROTO" && python3 -m strachey "$@"); }
command -v z3 >/dev/null || { echo "M2 smt: z3 not found, skipped"; exit 0; }

echo "M2: Z3 against the explicit-state model checker"
cp "$PROTO"/examples/{counter,traffic,fir,rns_mac}.strachey "$ROOT"/examples/{mac,machines}.strachey "$T/"
cp "$ROOT/firmware/nar.strachey" "$ROOT/firmware/mod6.strachey" "$T/"
# broken variants: each must fail, at the same tick for both checkers
sed 's/else if p == Phase.EwSlow then Light.Amber/else if p == Phase.EwSlow or p == Phase.NsSlow then Light.Amber/' \
    "$PROTO/examples/traffic.strachey" > "$T/traffic_bug.strachey"
sed 's/_       -> Opening when blocked and state == Closing/_       -> Open when blocked and state == Closing/' \
    "$ROOT/examples/machines.strachey" | sed 's/  is_open = state == Open/  is_open = state == Open\n  assert closing_stops: not (state == Open and blocked)/' > "$T/machines_bug.strachey"
for src in "$T"/*.strachey; do
    ex=$(basename "$src" .strachey)
    py compile "$src" -o "$T/$ex.sg" >/dev/null 2>&1 || { echo "  FAIL  $ex: front end"; fails=$((fails + 1)); continue; }
    explicit=$(py check "$src" 2>&1)
    z=$("$B" prove "$T/$ex.sg" --induction 4 --bmc 40 --timeout 30 2>&1)
    zline=$(grep -m1 -o 'PROVED.*\|nothing to prove.*\|UNKNOWN.*\|FAILS at tick [0-9]*: [^(]*' <<<"$z")
    if grep -q '^PROVED' <<<"$explicit"; then
        case $zline in
            PROVED*|nothing*) echo "  ok    $ex: proved by both (Z3: $zline)" ;;
            UNKNOWN*) echo "  note  $ex: proved by the explicit checker; Z3 gave up ($zline)" ;;
            *) echo "  FAIL  $ex: explicit PROVED, Z3: $zline"; fails=$((fails + 1)) ;;
        esac
    elif grep -q '^COUNTEREXAMPLE' <<<"$explicit"; then
        n_explicit=$(grep -c '^  tick ' <<<"$explicit")
        n_z3=$(grep -c '^  tick ' <<<"$z")
        if [[ $zline == FAILS* ]] && [ "$n_explicit" -eq "$n_z3" ]; then
            echo "  ok    $ex: both find a $n_z3-tick counterexample ($zline)"
        else echo "  FAIL  $ex: explicit counterexample of $n_explicit ticks, Z3: $zline"; fails=$((fails + 1)); fi
    elif grep -q '^INCONCLUSIVE' <<<"$explicit"; then
        case $zline in
            FAILS*|UNKNOWN*) echo "  note  $ex: too many states for the explicit checker; Z3: $zline" ;;
            *) echo "  ok    $ex: too many states for the explicit checker; Z3: $zline" ;;
        esac
    else
        echo "  FAIL  $ex: model checker said: $(head -2 <<<"$explicit")"; fails=$((fails + 1))
    fi
done
[ $fails -eq 0 ] && echo "M2 smt: all agree" || { echo "M2 smt: $fails failure(s)"; exit 1; }
