#!/usr/bin/env bash
# M8 acceptance: a CNF compiled into a Strachey design that decides it (sat/cnf2strachey.py),
# whose answer is certified in Lean (formal/SatCheck.lean).
#
#   1. Every executor gives the same answer at the same tick: the host, the Lean oracle and
#      the engine RTL (the AC701 large build in Verilator). The design's asserts not_sat /
#      not_unsat fail the tick after it knows, so the failure line is the answer.
#   2. Fuzz: random 3-SAT at the threshold (4.26 clauses per variable) and pigeonhole
#      instances. Each design's word stream (`strachey stream`) becomes a model or an LRAT
#      proof (sat/lrat.py), which strachey-satcheck checks in Lean; the answer is compared
#      with Z3's when z3 is on the PATH.
#   3. Lean rejects a proof with a hint removed, a model with a literal flipped, and a proof
#      offered for another CNF.
#   4. STRACHEY_DEVICE (e.g. /dev/ttyUSB0): the board streams the same words as the host, and
#      its proof and model pass Lean. Needs the AC701 large bitstream (2,048 locals a
#      template): make -C platform/ac701 program-large.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
SIM=$ROOT/platform/verilator/build
ORACLE=$ROOT/formal/.lake/build/bin/strachey-oracle
CHECK=$ROOT/formal/.lake/build/bin/strachey-satcheck
G=$ROOT/sat
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
[ -x "$CHECK" ] || { echo "build the checker first: (cd formal && lake build strachey-satcheck)"; exit 1; }
HAVE_Z3=0; command -v z3 >/dev/null && HAVE_Z3=1

# design NAME CNF SLOTS POOL: the generated design and its image
design() {
    python3 "$G/cnf2strachey.py" "$2" -o "$T/$1.strachey" --slots "$3" --pool "$4" &&
        "$B" compile "$T/$1.strachey" -o "$T/$1.sti" >/dev/null
}
answer() { grep -o 'FAILED at tick [0-9]* lane 0: assert s.not_[a-z]* failed' || true; }

echo "== 1. executors agree"
python3 "$G/gencnf.py" php 3 2 "$T/php32.cnf"
python3 "$G/gencnf.py" rand 10 43 1 "$T/r10.cnf"
for n in php32 r10; do
    design "$n" "$T/$n.cnf" 8 64
    h=$({ "$B" run "$T/$n.sti" --ticks 2000 || true; } | answer)
    [ -n "$h" ] || { bad "$n: no answer on the host"; continue; }
    for ex in "$ORACLE:Lean oracle" "$SIM/engine_sim_ac701l:engine RTL (AC701 large build)" "$SIM/engine_sim_4:engine RTL (4 cores)"; do
        x=$({ "${ex%%:*}" "$T/$n.sti" --ticks 2000 2>&1 || true; } | answer)
        [ "$x" = "$h" ] && ok "$n on the ${ex#*:}: $h" || bad "$n on the ${ex#*:}: '$x', host '$h'"
    done
done

# certify NAME CNF WORDS: the stream's answer, checked in Lean; prints SAT/UNSAT/UNKNOWN
certify() {
    local r
    r=$({ python3 "$G/lrat.py" "$2" "$3" -o "$T/$1.cert" || true; } | head -1)
    case "$r" in
    "s SATISFIABLE"*) "$CHECK" "$2" --sat "$T/$1.cert" >"$T/$1.lean" && echo SAT || echo "BAD-MODEL" ;;
    "s UNSATISFIABLE"*) "$CHECK" "$2" --unsat "$T/$1.cert" >"$T/$1.lean" && echo UNSAT || echo "BAD-PROOF" ;;
    *) echo UNKNOWN ;;
    esac
}

echo "== 2. fuzz: answers certified in Lean$( [ $HAVE_Z3 = 1 ] && echo ', against Z3')"
cases=()
for n in 12 20 30 40 50; do for seed in 1 2 3 4 5 6; do
    python3 "$G/gencnf.py" rand "$n" $(( (n * 426 + 50) / 100 )) "$seed" "$T/r${n}_$seed.cnf"
    cases+=("r${n}_$seed")
done; done
for p in "4 3" "5 4" "6 5"; do set -- $p; python3 "$G/gencnf.py" php "$1" "$2" "$T/php$1$2.cnf"; cases+=("php$1$2"); done
nsat=0; nunsat=0; ticks=0
for n in "${cases[@]}"; do
    design "$n" "$T/$n.cnf" 64 2048 || { bad "$n: compile"; continue; }
    "$B" stream "$T/$n.sti" --ticks 20000000 -o "$T/$n.words" 2>"$T/$n.stream"
    a=$(certify "$n" "$T/$n.cnf" "$T/$n.words")
    if [ $HAVE_Z3 = 1 ]; then
        z=$({ z3 -dimacs "$T/$n.cnf" || true; } | head -1 | tr a-z A-Z)
        [ "$a" = "$z" ] || { bad "$n: $a, Z3 $z"; continue; }
    fi
    case "$a" in SAT) nsat=$((nsat + 1));; UNSAT) nunsat=$((nunsat + 1));; *) bad "$n: $a"; continue;; esac
    ticks=$((ticks + $(grep -o 'in [0-9]* ticks' "$T/$n.stream" | grep -o '[0-9]*')))
done
[ $((nsat + nunsat)) = ${#cases[@]} ] && ok "${#cases[@]} CNFs: $nsat SAT (models checked), $nunsat UNSAT (LRAT proofs checked by Lean), $ticks ticks in all"

echo "== 3. Lean rejects bad certificates"
python3 "$G/lrat.py" "$T/php54.cnf" "$T/php54.words" -o "$T/good.lrat" >/dev/null || true
sed '3s/ [0-9]* 0$/ 0/' "$T/good.lrat" > "$T/bad.lrat"
"$CHECK" "$T/php54.cnf" --unsat "$T/bad.lrat" >/dev/null && bad "a proof with a hint removed passed" || ok "a proof with a hint removed fails"
"$CHECK" "$T/php65.cnf" --unsat "$T/good.lrat" >/dev/null && bad "a proof for another CNF passed" || ok "a proof for another CNF fails"
sat1=$(for n in "${cases[@]}"; do [ "$(head -1 "$T/$n.cert" | cut -c1)" = v ] && { echo "$n"; break; }; done)
awk 'NR==1{ $2 = -$2 } {print}' "$T/$sat1.cert" > "$T/bad.model"
"$CHECK" "$T/$sat1.cnf" --sat "$T/bad.model" >/dev/null && bad "a model with a literal flipped passed" || ok "a model with a literal flipped fails ($sat1)"

if [ -n "${STRACHEY_DEVICE:-}" ]; then
    echo "== 4. on the board ($STRACHEY_DEVICE)"
    python3 "$G/gencnf.py" rand 20 85 4 "$T/b20u.cnf"     # unsatisfiable
    python3 "$G/gencnf.py" rand 20 85 1 "$T/b20s.cnf"     # satisfiable
    for n in php54 b20u b20s; do
        cnf=$T/$n.cnf
        design "${n}_b" "$cnf" 48 1024
        "$B" stream "$T/${n}_b.sti" -o "$T/${n}_h.words" 2>/dev/null
        if ! "$B" stream "$T/${n}_b.sti" --device "$STRACHEY_DEVICE" -o "$T/${n}_d.words" 2>"$T/${n}_d.err"; then
            bad "$n on the board: $(tail -1 "$T/${n}_d.err") (the large bitstream: make -C platform/ac701 program-large)"
            continue
        fi
        cmp -s "$T/${n}_h.words" "$T/${n}_d.words" || { bad "$n: the board's words differ from the host's"; continue; }
        a=$(certify "${n}_d" "$cnf" "$T/${n}_d.words")
        case "$a" in SAT|UNSAT) ok "$n on the board: $a, certified by Lean; $(cut -d';' -f1 "$T/${n}_d.err" | sed 's/^stream: //') (the same words as the host)";;
                    *) bad "$n on the board: $a";; esac
    done
fi

if [ $fails = 0 ]; then echo "M8: all checks passed"; else echo "M8: $fails check(s) failed"; exit 1; fi
