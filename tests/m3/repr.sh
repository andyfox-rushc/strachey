#!/usr/bin/env bash
# M3: representations (`T as R`, docs/plan.md M3). Residues are realised by the proved
# decomposition: an `as rns` register gives exactly the graph that `decompose` gives, and the
# checksums of the undecomposed design. The binary encodings never change the graph. Every
# representation is checked against its type, and `strachey repr` reports the encodings,
# declared or chosen by the tools, against a golden file.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
sum() { grep -o 'checksum [0-9a-f]*' | head -1; }

echo "M3: as rns = the proved decomposition"
EX=$ROOT/examples
# mac_split with the decomposition asked for by the accumulator's type instead
sed -e 's/reg acc: Mod\[1001\]/reg acc: Mod[1001] as rns(7, 11, 13)/' -e '/^  decompose u by/d' \
    "$EX/mac_split.strachey" > "$T/mac_rns.strachey"
# and through a named type, on a lone process (the one-instance system)
sed -e 's/^type Operand = Int\[0..7\]/type Operand = Int[0..7]\ntype Acc = Mod[1001] as rns(13, 7, 11)/' \
    -e 's/reg acc: Mod\[1001\]/reg acc: Acc/' "$EX/mac.strachey" > "$T/mac_lone.strachey"
"$B" sg "$EX/mac_split.strachey" > "$T/a.sg" && "$B" sg "$T/mac_rns.strachey" > "$T/b.sg" &&
    if cmp -s "$T/a.sg" "$T/b.sg"; then ok "acc as rns(7, 11, 13): the graph of decompose u by {mod 7, mod 11, mod 13}"
    else bad "acc as rns(7, 11, 13): graph differs from mac_split"; diff "$T/a.sg" "$T/b.sg" | head; fi
for pair in "mac_split:mac_rns" "mac:mac_lone"; do
    ref=${pair%%:*} got=${pair##*:}
    src=$EX/$ref.strachey; [ -f "$src" ] || src=$T/$ref.strachey
    tgt=$T/$got.strachey
    "$B" compile "$src" -o "$T/r.sti" >/dev/null 2>&1 || "$B" compile "$src" --top mac -o "$T/r.sti" >/dev/null
    "$B" compile "$tgt" -o "$T/g.sti" >/dev/null 2>&1 || "$B" compile "$tgt" --top mac -o "$T/g.sti" >/dev/null
    n=$("$B" dump "$T/g.sti" | grep -c '^proc ')
    a=$("$B" run "$T/r.sti" --ticks 3000 --lanes 3 --seed 4 | sum)
    b=$("$B" run "$T/g.sti" --ticks 3000 --lanes 3 --seed 4 --threads 4 | sum)
    if [[ -n "$a" && "$a" == "$b" && "$n" -ge 4 ]]; then ok "$got: $n processes, $b = $ref"
    else bad "$got: '$b' ($n processes), $ref '$a'"; fi
done

echo "M3: binary encodings leave the graph as it is"
sed -E 's/ as (twos|binary\(3\)|onehot)//' "$EX/repr.strachey" > "$T/plain.strachey"
"$B" sg "$EX/repr.strachey" > "$T/a.sg" && "$B" sg "$T/plain.strachey" > "$T/b.sg" &&
    if cmp -s "$T/a.sg" "$T/b.sg"; then ok "repr.strachey: twos, binary and onehot change nothing"
    else bad "repr.strachey: the binary encodings changed the graph"; fi

echo "M3: the encodings the tools report"
"$B" repr "$EX/repr.strachey" > "$T/repr.txt" 2>&1
if [ "${STRACHEY_UPDATE:-}" = 1 ]; then cp "$T/repr.txt" "$ROOT/tests/m3/repr.expected"; fi
if diff -u "$ROOT/tests/m3/repr.expected" "$T/repr.txt" > "$T/d"; then ok "strachey repr examples/repr.strachey as expected"
else bad "strachey repr differs"; cat "$T/d"; fi
for ex in fifo bits machines histogram; do
    if "$B" repr "$EX/$ex.strachey" > "$T/x.txt" 2>&1; then ok "$ex: $(tail -1 "$T/x.txt")"
    else bad "$ex: $(cat "$T/x.txt")"; fi
done

echo "M3: representations are checked against their types"
P='proc p(x: Int[0..20]) -> (y: Int[0..20]) {
  reg r: TT = 0
  next r = x
  y = r
}'
reject() {   # type, expected message fragment
    printf '%s\n' "${P//TT/$1}" > "$T/rj.strachey"
    local m
    m=$("$B" sg "$T/rj.strachey" 2>&1 >/dev/null)
    if [[ "$m" == *"$2"* ]]; then ok "$1: ${m#strachey: }"; else bad "$1: wanted '$2', got '$m'"; fi
}
reject 'Int[0..20] as twos(5)'      'Int[0..20] needs 6 bits'
reject 'Int[-3..20] as binary'      'unsigned binary needs values >= 0'
reject 'Int[0..20] as offset(4)'    'Int[0..20] needs 5 bits'
reject 'Int[0..200] as onehot'      'one-hot needs 201 bits'
reject 'Int[0..20] as gray(3)'      'gray takes no arguments'
reject 'Bool as gray'               'gray is for Int, Mod and enums'
reject 'Int[0..20] as rns(3, 7)'    'residues are realised for Mod[m]'
reject 'Mod[1001] as rns(7, 11)'    'the product of the moduli must be 1001'
reject 'Mod[1001] as rns(7, 7, 13)' '7 and 7 are not coprime'
reject 'Int[0..20] as sevenseg'     'unknown representation sevenseg'
reject 'Int[0..20] as twos(0)'      'the width must be 1..64'
printf 'type Z = Int[0..9] as twos(2)\nproc p(x: Bool) -> (y: Bool) {\n  y = x\n}\n' > "$T/rj.strachey"
m=$("$B" sg "$T/rj.strachey" 2>&1 >/dev/null)
[[ "$m" == *"needs 5 bits"* ]] && ok "an unused type is checked too: ${m#strachey: }" || bad "unused type: '$m'"
cat > "$T/rj.strachey" <<'SRC'
type A = Mod[1001] as rns(7, 11, 13)
proc p(x: Int[0..7]) -> (y: A) {
  reg r: A = 0
  reg c: Int[0..3] = 0
  next r = r + x
  next c = wrap<Int[0..3]>(c + 1)
  y = r
}
SRC
m=$("$B" sg "$T/rj.strachey" 2>&1 >/dev/null)
[[ "$m" == *"registers must all be mod[1001]"* ]] && ok "outside the proved fragment: ${m#strachey: }" || bad "fragment: '$m'"
m=$("$B" sg "$T/mac_rns.strachey" 2>&1 >/dev/null; sed 's/^  y = u.s/  decompose u by {mod 7, mod 11, mod 13}\n  y = u.s/' "$T/mac_rns.strachey" > "$T/both.strachey"; "$B" sg "$T/both.strachey" 2>&1 >/dev/null)
[[ "$m" == *"already as rns(7, 11, 13)"* ]] && ok "decompose and as rns together: ${m#strachey: }" || bad "both: '$m'"

if ((fails)); then echo "M3 representations: $fails FAILED"; exit 1; fi
echo "M3 representations: all agree"
