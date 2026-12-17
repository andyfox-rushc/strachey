#!/usr/bin/env bash
# M5: small tables as an engine primitive (image 0.3, docs/plan.md M5). A `table` is read-only
# data in the image, shared by every instance; a read is one `tbl` node. examples/crc.strachey
# computes a CRC-8 bit by bit and by table; an assert compares the two at every tick, and the
# same image gives the same checksum on every executor. Table declarations are checked.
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
sum() { grep -o 'checksum [0-9a-f]*\|FAILED at tick [0-9]* lane [0-9]*' | head -1; }

echo "M5: tables on every executor"
"$B" compile "$ROOT/examples/crc.strachey" -o "$T/crc.sti" >/dev/null
"$B" dump "$T/crc.sti" > "$T/crc.dump"
nt=$(grep -c '^table ' "$T/crc.dump")
head=$(head -1 "$T/crc.dump")
[[ "$nt" == 1 && "$head" == "sti 0.3"* ]] && ok "crc: image 0.3, three instances share one 256-word table" ||
    bad "crc: $nt tables, '$head'"
args="--ticks 600 --lanes 2 --seed 3"
ref=$("$B" run "$T/crc.sti" $args --check | sum)
[[ "$ref" == checksum* ]] && ok "host: $ref (the assert holds: bits = table)" || bad "host: '$ref'"
want() { [[ "$2" == "$ref" ]] && ok "$1: $2" || bad "$1: '$2', host '$ref'"; }
want "host, 4 threads" "$("$B" run "$T/crc.sti" $args --threads 4 | sum)"
want lean "$("$ORACLE" "$T/crc.sti" $args | sum)"
for n in 1 4 8; do
    [ -x "$SIM/engine_sim_$n" ] && want "rtl, $n cores" "$("$SIM/engine_sim_$n" "$T/crc.sti" $args 2>&1 | sum)"
done
# the table and the bitwise step are the same function: every executor, one process each
for top in crc_bits crc_tab; do "$B" compile "$ROOT/examples/crc.strachey" --top $top -o "$T/$top.sti" >/dev/null; done
a=$("$B" run "$T/crc_bits.sti" $args | sum) b=$("$B" run "$T/crc_tab.sti" $args | sum)
c=$("$SIM/engine_sim_1" "$T/crc_tab.sti" $args 2>&1 | sum)
[[ "$a" == "$b" && "$b" == "$c" ]] && ok "crc_bits = crc_tab: $a ($(grep -c '^  @' <("$B" dump "$T/crc_bits.sti")) nodes, $(grep -c '^  @' <("$B" dump "$T/crc_tab.sti")))" ||
    bad "crc_bits '$a', crc_tab '$b', rtl '$c'"

echo "M5: table declarations are checked"
reject() {   # declarations and body, expected message fragment
    printf 'type Byte = Int[0..255]\nfn sq(k: Int[0..3]) -> Int[0..9] = k * k\n%s\n' "$1" > "$T/rj.strachey"
    local m
    m=$("$B" sg "$T/rj.strachey" 2>&1 >/dev/null)
    if [[ "$m" == *"$2"* ]]; then ok "${m#strachey: }"; else bad "wanted '$2', got '$m'"; fi
}
reject 'proc p(x: Int[0..3]) -> (y: Int[0..9]) {
  table t: Int[0..9][4] = [0, 1, 4, 9]
  write t[x] = 0
  y = t[x]
}' 't is a table: it cannot be written'
reject 'proc p(x: Int[0..4]) -> (y: Int[0..9]) {
  table t: Int[0..9][4] = sq
  y = t[x]
}' 'Int[0..4]'
reject 'proc p(x: Int[0..3]) -> (y: Int[0..9]) {
  table t: Int[0..9][4] = [0, 1, 4]
  y = t[x]
}' '3 initial values for 4 words'
reject 'proc p(x: Int[0..3]) -> (y: Int[0..8]) {
  table t: Int[0..8][4] = sq
  y = t[x]
}' 'value 9 not in Int[0..8]'
reject 'proc p(x: Int[0..3]) -> (y: Int[0..9]) {
  table t: Int[0..9][5000] = 0
  y = t[x]
}' 'size 5000 is not in 1..4096'
reject 'fn f(k: Int[0..3]) -> Int[0..9] = t[k]
proc p(x: Int[0..3]) -> (y: Int[0..9]) {
  table t: Int[0..9][4] = sq
  y = f(x)
}' 'unknown name t in p'
# a constant index is read at compile time
printf 'fn sq(k: Int[0..3]) -> Int[0..9] = k * k\nproc p(x: Int[0..3]) -> (y: Int[0..9]) {\n  table t: Int[0..9][4] = sq\n  y = t[3]\n}\n' > "$T/c.strachey"
"$B" sg "$T/c.strachey" | grep -q 'const int\[0,9\] 9' && ! "$B" sg "$T/c.strachey" | grep -q ' tbl ' &&
    ok "t[3] is the constant 9" || bad "t[3]: $("$B" sg "$T/c.strachey")"

if ((fails)); then echo "M5 tables: $fails FAILED"; exit 1; fi
echo "M5 tables: all agree"
