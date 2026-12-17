#!/usr/bin/env bash
# M3: memories (docs/plan.md M3). examples/fifo.strachey against an independent model that
# keeps real arrays (tests/m3/mem_ref.py), two wrong semantics as negative controls, and the
# static checks. tests/m1/executors.sh runs the same image on every executor.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
sum() { grep -o 'checksum [0-9a-f]*' | head -1; }

echo "M3: memories = the array model"
"$B" compile "$ROOT/examples/fifo.strachey" -o "$T/fifo.sti" >/dev/null || bad "fifo: compile"
for a in "1000 2 1" "3000 3 7" "500 1 42"; do
    set -- $a
    want=$(python3 "$ROOT/tests/m3/mem_ref.py" "$1" "$2" "$3")
    got=$("$B" run "$T/fifo.sti" --ticks "$1" --lanes "$2" --seed "$3" --threads 2 --check | sum)
    if [[ -n "$got" && "$got" == "$want" ]]; then ok "fifo+regfile [ticks $1 lanes $2 seed $3] $got"
    else bad "fifo+regfile [ticks $1 lanes $2 seed $3] model '$want', C++ '$got'"; fi
done

echo "M3: the checksum tells the semantics apart (negative controls)"
sed "s|os.path.dirname(os.path.abspath(__file__)), \"..\", \"..\"|\"$ROOT\"|" "$ROOT/tests/m3/mem_ref.py" > "$T/m.py"
python3 - "$T" <<'PY'
import sys
t = sys.argv[1]
s = open(f"{t}/m.py").read()
raw = s.replace("            nlast = rf[ra]\n", "").replace("rf, last = nrf, nlast", "rf, last = nrf, nrf[ra]")
order = s.replace("""            if we:
                nrf[wa] = d
            nrf[wb] = e""", """            nrf[wb] = e
            if we:
                nrf[wa] = d""")
assert raw != s and order != s
open(f"{t}/raw.py", "w").write(raw)
open(f"{t}/order.py", "w").write(order)
PY
real=$(python3 "$T/m.py" 1000 2 1)
for c in raw:read-after-write order:first-write-wins; do
    if [ "$(python3 "$T/${c%%:*}.py" 1000 2 1)" != "$real" ]; then ok "${c#*:} would change the checksum"
    else bad "${c#*:} gives the same checksum"; fi
done

echo "M3: memories are checked statically"
reject() {   # $1 what, $2 expected message fragment, $3 body of proc p
    printf 'proc p(a: Int[0..9], v: Int[0..3]) -> (o: Int[0..3]) {\n%s\n}\n' "$3" > "$T/r.strachey"
    out=$("$B" sg "$T/r.strachey" 2>&1)
    if [ $? != 0 ] && grep -qF "$2" <<<"$out"; then ok "$1: $out"; else bad "$1: '$out'"; fi
}
reject "address may be out of range" "may lie outside 0..7" "  mem m: Int[0..3][8] = 0
  o = m[a]"
reject "write address out of range" "may lie outside 0..7" "  mem m: Int[0..3][8] = 0
  write m[a] = v
  o = 0"
reject "wrong number of initial values" "3 initial values for 4 words" "  mem m: Int[0..3][4] = [1, 2, 3]
  o = m[0]"
reject "initial value outside the word type" "initial value 9 not in Int[0..3]" "  mem m: Int[0..3][4] = 9
  o = m[0]"
reject "a memory is not a value" "is a memory" "  mem m: Int[0..3][4] = 0
  o = m"
reject "written value outside the word type" "does not fit Int[0..3]" "  mem m: Int[0..3][4] = 0
  write m[1] = a
  o = m[1]"

if [ $fails = 0 ]; then echo "M3 memories: all agree"; else echo "M3 memories: $fails FAILED"; exit 1; fi
