#!/usr/bin/env bash
# M1 host-side acceptance tests (docs/plan.md, M1).
#
#  1. Conformance: for every example, the C++ reducer running the binary .sti image gives the
#     same golden checksum as the reference interpreter (strachey-0.1), at 1 and 4 threads.
#  2. Image: .sti round-trips (dump of SG-compiled image == dump of decoded image), and a
#     corrupted image is refused.
#  3. Decomposition: `decompose` of the Mod[1001] mac by {7, 11, 13} preserves the checksum,
#     and an equivalence miter is proved exhaustively by the model checker; a corrupted
#     reconstruction is caught (negative control).
#  4. Refusals: decompositions outside the proved fragment are rejected.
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

echo "M1: conformance (reference interpreter vs C++ graph reducer on .sti)"
python3 "$PROTO/examples/gen_ring.py" 64 4 > "$T/ring.strachey"
for src in "$PROTO"/examples/{counter,traffic,fir,rns_mac}.strachey "$ROOT/examples/mac.strachey" "$T/ring.strachey"; do
    ex=$(basename "$src" .strachey)
    py compile "$src" -o "$T/$ex.sg" >/dev/null || { bad "$ex: front end"; continue; }
    "$B" compile "$T/$ex.sg" -o "$T/$ex.sti" >/dev/null || { bad "$ex: compile to .sti"; continue; }
    for args in "--ticks 500 --seed 1" "--ticks 200 --lanes 3 --seed 9"; do
        ref=$(py sim "$src" $args | sum)
        c1=$("$B" run "$T/$ex.sti" $args --threads 1 --check | sum)
        c4=$("$B" run "$T/$ex.sti" $args --threads 4 | sum)
        if [[ -n "$ref" && "$ref" == "$c1" && "$c1" == "$c4" ]]; then ok "$ex [$args] $ref"
        else bad "$ex [$args] ref='$ref' c1='$c1' c4='$c4'"; fi
    done
done

echo "M1: portable image"
if diff <("$B" dump "$T/fir.sg") <("$B" dump "$T/fir.sti") >/dev/null; then ok "fir: .sti round-trips"
else bad "fir: dump differs after encode/decode"; fi
cp "$T/fir.sti" "$T/corrupt.sti"
printf '\x55' | dd of="$T/corrupt.sti" bs=1 seek=100 conv=notrunc status=none
if "$B" run "$T/corrupt.sti" --ticks 1 2>&1 | grep -q "CRC mismatch"; then ok "corrupt image refused"
else bad "corrupt image accepted"; fi

echo "M1: decomposition of mac.u by {mod 7, mod 11, mod 13}"
"$B" decompose "$T/mac.sg" --inst u --by 7,11,13 -o "$T/mac_rns.sg" 2>/dev/null || bad "decompose failed"
for args in "--ticks 1000 --seed 1" "--ticks 300 --lanes 5 --seed 4"; do
    a=$("$B" run "$T/mac.sg" $args | sum)
    b=$("$B" run "$T/mac_rns.sg" $args --threads 4 --check | sum)
    if [[ -n "$a" && "$a" == "$b" ]]; then ok "decomposed checksum unchanged [$args] $a"
    else bad "decomposed checksum differs [$args] '$a' vs '$b'"; fi
done
if [[ $(grep -c '^  %.* = .* mod\[1001\]' <(sed -n '/^proc mac__mod/,/^end/p' "$T/mac_rns.sg")) == 0 ]]; then
    ok "lanes are carry-free: no Mod[1001] node left in any lane"
else bad "Mod[1001] datapath leaked into a lane"; fi
py compile "$ROOT/tests/m1/mac_miter.strachey" -o "$T/miter.sg" >/dev/null
"$B" decompose "$T/miter.sg" --inst v --by 7,11,13 -o "$T/miter_rns.sg" 2>/dev/null
if py check "$T/miter_rns.sg" | grep -q '^PROVED'; then ok "miter: decomposed v == u in all reachable states (model checked)"
else bad "miter not proved"; fi
sed 's/const int\[924,924\] 924/const int[923,923] 923/' "$T/miter_rns.sg" > "$T/miter_bad.sg"
if py check "$T/miter_bad.sg" | grep -q '^COUNTEREXAMPLE'; then ok "negative control: corrupted CRT caught"
else bad "negative control not caught"; fi
"$B" decompose "$T/rns_mac.sg" --inst ref --by 7,11,13 -o "$T/rns2.sg" 2>/dev/null
a=$("$B" run "$T/rns_mac.sg" --ticks 1000 --lanes 2 | sum); b=$("$B" run "$T/rns2.sg" --ticks 1000 --lanes 2 | sum)
if [[ -n "$a" && "$a" == "$b" ]]; then ok "rns_mac: decomposing ref keeps the monitor's assert and checksum"
else bad "rns_mac decomposition '$a' vs '$b'"; fi

echo "M1: refusals"
refuse() {   # $1 = sg, $2 = inst, $3 = moduli, $4 = expected reason
    if "$B" decompose "$T/$1" --inst "$2" --by "$3" 2>&1 >/dev/null | grep -q "$4"; then ok "refused $2 by {$3}: $4"
    else bad "not refused: $1 $2 by {$3}"; fi
}
refuse mac.sg u 7,11 "do not meet in the identity"
refuse mac.sg u 7,143,13 "not coprime"
refuse mac.sg u 7,11,2 "does not divide"
refuse mac.sg w 7,11,13 "not Mod"
cat > "$T/sat.strachey" <<'EOF'
proc satacc(a: Int[0..7]) -> (s: Mod[1001]) {
  reg acc: Mod[1001] = 0
  next acc = if val(acc) >= 990 then acc else acc + a
  s = acc
}
system top(a: Int[0..7]) -> (s: Mod[1001]) {
  inst u = satacc(a)
  s = u.s
}
EOF
py compile "$T/sat.strachey" -o "$T/sat.sg" >/dev/null
refuse sat.sg u 7,11,13 "not a homomorphism"

if ((fails)); then echo "M1: $fails FAILED"; exit 1; fi
echo "M1: all passed"
