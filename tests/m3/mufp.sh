#!/usr/bin/env bash
# M3: μFP combinators in the source (`circuit NAME = ...`, docs/plan.md M3). The laws of
# formal/Strachey/Mu.lean are checked on instances with Z3: both sides of each law, built
# with the combinators, agree at every tick for every input sequence, and false laws give a
# counterexample. The row-built adder is proved to add. examples/mufp.strachey runs the same
# on the host, the Lean oracle and the engine. The combinators' errors are checked.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
ORACLE=$ROOT/formal/.lake/build/bin/strachey-oracle
SIM=$ROOT/platform/verilator/build
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
sum() { grep -o 'checksum [0-9a-f]*' | head -1; }

echo "M3: the μFP laws on instances (Z3)"
while IFS=$'\t' read -r law want text; do
    python3 "$ROOT/tests/m3/mufp_laws.py" "$B" "$law" "$T/$law.strachey" 2>"$T/err" || { bad "$law: $(tail -1 "$T/err")"; continue; }
    "$B" compile "$T/$law.strachey" --top law -o "$T/$law.sti" >/dev/null 2>"$T/err" || { bad "$law: $(cat "$T/err")"; continue; }
    r=$("$B" prove "$T/$law.sti" --timeout 120 | head -1)
    if [[ $want == holds && $r == *PROVED* ]]; then ok "$law: $text (proved)"
    elif [[ $want == fails && $r == *FAILS* ]]; then ok "$law: $text is false (counterexample)"
    else bad "$law ($want): $r"; fi
done < <(python3 "$ROOT/tests/m3/mufp_laws.py" --list)

echo "M3: row(8, fa) adds"
python3 - "$ROOT/examples/mufp.strachey" > "$T/add.strachey" <<'PY'
import sys
src = open(sys.argv[1]).read()
src = src[:src.index("system mufp")]
n = 8
ins = ["c: Bool"] + [f"a_{k}: Bool" for k in range(n)] + [f"b_{k}: Bool" for k in range(n)]
args = ["c"] + [f"a_{k}" for k in range(n)] + [f"b_{k}" for k in range(n)]
bit = lambda e, k: f"(if {e} then {2 ** k} else 0)"
a = " + ".join(bit(f"a_{k}", k) for k in range(n))
b = " + ".join(bit(f"b_{k}", k) for k in range(n))
s = " + ".join(bit(f"r.s_{k}", k) for k in range(n)) + " + " + bit("r.co", n)
print(src + f"""proc chk({", ".join(ins)}) -> (ok: Bool) {{
  inst r = add8({", ".join(args)})
  assert adds: {s} == {a} + {b} + (if c then 1 else 0)
  ok = true
}}""")
PY
"$B" compile "$T/add.strachey" --top chk -o "$T/add.sti" >/dev/null
r=$("$B" prove "$T/add.sti" | head -1)
[[ $r == *PROVED* ]] && ok "the 8-bit ripple-carry adder equals integer addition (proved)" || bad "add8: $r"
# a wrong cell (the carry ignores a) must be caught
awk '/^proc fa\(/{f=1} f && /co = /{sub(/co = .*/, "co = (a and b) or (c and b)"); f=0} {print}' "$T/add.strachey" > "$T/add_bad.strachey"
"$B" compile "$T/add_bad.strachey" --top chk -o "$T/add_bad.sti" >/dev/null
r=$("$B" prove "$T/add_bad.sti" | head -1)
[[ $r == *FAILS* ]] && ok "with a wrong carry: a counterexample" || bad "add8 with a wrong cell: $r"

echo "M3: examples/mufp.strachey on every executor"
"$B" compile "$ROOT/examples/mufp.strachey" -o "$T/mufp.sti" >/dev/null || bad "mufp: compile"
args="--ticks 300 --lanes 2 --seed 7"
ref=$("$B" run "$T/mufp.sti" $args --threads 1 --check | sum)
line="mufp: $ref:"
want() { if [[ "$2" == "$ref" ]]; then line="$line $1"; else line="$line $1=MISMATCH('$2')"; fails=$((fails + 1)); fi; }
want host4 "$("$B" run "$T/mufp.sti" $args --threads 4 | sum)"
[ -x "$ORACLE" ] && want lean "$("$ORACLE" "$T/mufp.sti" $args | sum)"
for c in 1 4; do [ -x "$SIM/engine_sim_$c" ] && want "rtl$c" "$("$SIM/engine_sim_$c" "$T/mufp.sti" $args | sum)"; done
[[ $line == *MISMATCH* ]] && printf '  FAIL  %s\n' "$line" || ok "$line"

echo "M3: the combinators' errors"
BASE='proc f(x: Int[0..9], y: Int[0..9]) -> (u: Int[0..9], v: Int[0..9]) {
  u = x
  v = y
}
proc one(x: Int[0..9]) -> (w: Int[0..9]) {
  w = x
}
proc fan(x: Int[0..9]) -> (u: Int[0..9], v: Int[0..9]) {
  u = x
  v = x
}
system s2(a: Bool) -> (b: Bool) {
  inst q = nn(a)
  b = q.b
}
proc nn(a: Bool) -> (b: Bool) {
  reg r: Bool = false
  next r = a
  b = r
}
'
reject() {   # circuit definition, expected message fragment
    printf '%s\n%s\n' "$BASE" "$1" > "$T/rj.strachey"
    local m
    m=$("$B" sg "$T/rj.strachey" --top c 2>&1 >/dev/null)
    if [[ "$m" == *"$2"* ]]; then ok "${1#circuit }: ${m#strachey: }"; else bad "$1: wanted '$2', got '$m'"; fi
}
reject 'circuit c = f ; one'          'f has 2 outputs, one has 1 inputs'
reject 'circuit c = f || f'           'two ports named x'
reject 'circuit c = col(2, fan)'      'has 1 inputs and 2 outputs'
reject 'circuit c = map(0, f)'        'the count must be 1..4096'
reject 'circuit c = loop(c, 0)'       'defined in terms of itself'
reject 'circuit c = f ; s2'           's2 is a system'
reject 'circuit c = f ; nope'         'line 22: unknown process nope'
reject 'circuit f = one'              'the name is taken'
reject 'circuit c = loop(f, 20)'      'initial value 20 not in Int[0..9]'
reject 'circuit c = loop(one, 0)'     'circuit c has no outputs'

if ((fails)); then echo "M3 μFP: $fails FAILED"; exit 1; fi
echo "M3 μFP: all agree"
