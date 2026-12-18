#!/usr/bin/env bash
# The programmer's manual (docs/manual.md, docs/strachey-manual.pdf): its examples compile, and
# the outputs it quotes are still what the tools print.
#
#   1. examples/manual/*.strachey: checksums and traces on the host, the Lean oracle and the
#      engine RTL; the compiler's messages for the manual's error examples.
#   2. prove: the crossing (bmc and 8-induction), its faulty first version's counterexample,
#      the FIFO; the PWM with its monitor (1-induction).
#   3. Verilog and VHDL (if Yosys is found: STRACHEY_YOSYS or the PATH): the PWM and the VHDL
#      counter against Verilator on the original RTL.
#   4. STRACHEY_DEVICE (e.g. /dev/ttyUSB0): the same checksums on the board.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
SIM=$ROOT/platform/verilator/build
ORACLE=$ROOT/formal/.lake/build/bin/strachey-oracle
E=$ROOT/examples/manual
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
# expect NAME PATTERN COMMAND...: the command's output contains the pattern
expect() {
    local name=$1 pat=$2; shift 2
    local out; out=$("$@" 2>&1)
    if grep -qF -- "$pat" <<<"$out"; then ok "$name"; else bad "$name"; tail -4 <<<"$out"; fi
}
csum() { grep -o 'checksum [0-9a-f]*' | head -1; }

echo "== 1. the examples"
for f in counter traffic traffic_v1 gcd tour; do
    "$B" compile "$E/$f.strachey" -o "$T/$f.sti" >/dev/null || bad "compile $f"
done
for f in fifo crc mac mac_split; do "$B" compile "$ROOT/examples/$f.strachey" -o "$T/$f.sti" >/dev/null; done
expect "counter: trace and checksum" "checksum f92864f193cf597d" "$B" run "$T/counter.sti" --ticks 12 --trace 12
expect "counter: tick 11" "tick 11: en=0 | q=5 carry=0" "$B" run "$T/counter.sti" --ticks 12 --trace 12
expect "tour: Mod and sat" "tick 0: a=3 m=11 | q=0 r=2 s=9" "$B" run "$T/tour.sti" --ticks 3 --trace 3
expect "traffic: trace" "tick 7: walk=0 | car=0 ped=1" "$B" run "$T/traffic.sti" --ticks 12 --trace 12 --seed 3
expect "gcd: trace" "tick 7: go=0 a=70 b=137 | g=3 done=1" "$B" run "$T/gcd.sti" --ticks 12 --trace 12 --seed 2
expect "traffic_v1: fails" "FAILED at tick 1268 lane 0: assert x.served failed" "$B" run "$T/traffic_v1.sti" --ticks 100000 --lanes 4
expect "mac = mac_split" "checksum 91f89cc2444cfa30" "$B" run "$T/mac_split.sti" --ticks 10000 --lanes 2
for c in "traffic 100000 4 50c8e4b1150d5505" "gcd 1000000 4 e16ae64fae031f09" "crc 100000 2 202abea907f4e574"; do
    set -- $c
    want="checksum $4"
    [ "$("$B" run "$T/$1.sti" --ticks "$2" --lanes "$3" --threads 4 | csum)" = "$want" ] && ok "$1: host" || bad "$1: host"
    if [ -x "$ORACLE" ] && [ "$2" -le 100000 ]; then
        [ "$("$ORACLE" "$T/$1.sti" --ticks "$2" --lanes "$3" | csum)" = "$want" ] && ok "$1: Lean oracle" || bad "$1: Lean oracle"
    fi
    if [ -x "$SIM/engine_sim_ac701l" ] && [ "$2" -le 100000 ]; then
        [ "$("$SIM/engine_sim_ac701l" "$T/$1.sti" --ticks "$2" --lanes "$3" | csum)" = "$want" ] && ok "$1: engine RTL" || bad "$1: engine RTL"
    fi
done
# the compiler's messages quoted in sections 3.3 and 3.8
printf 'proc p(a: Int[0..9]) -> (q: Int[0..9]) {\n  reg n: Int[0..9] = 0\n  next n = n + a\n  q = n\n}\nsystem s(a: Int[0..9]) -> (q: Int[0..9]) { inst u = p(a)\n q = u.q }\n' >"$T/e1.strachey"
expect "message: does not fit" "next n: Int[0..18] does not fit Int[0..9]" "$B" compile "$T/e1.strachey" -o "$T/e.sti"
printf 'proc p(a: Int[0..9]) -> (q: Int[0..9]) {\n  q = 9 / a\n}\nsystem s(a: Int[0..9]) -> (q: Int[0..9]) { inst u = p(a)\n q = u.q }\n' >"$T/e2.strachey"
expect "message: division" "division by a value of type Int[0..9], which may be 0" "$B" compile "$T/e2.strachey" -o "$T/e.sti"
printf 'proc p(a: Int[0..9]) -> (q: Int[0..9]) {\n  q = a\n}\nproc w(x: Int[0..9]) -> (y: Int[0..9]) {\n  y = x\n}\nsystem s(a: Int[0..9]) -> (q: Int[0..9], z: Int[0..9]) { inst u = p(a)\n inst v = w(u.q)\n q = u.q\n z = v.y }\n' >"$T/e3.strachey"
expect "message: registered links" "v.x reads u.q, which is not a registered output" "$B" compile "$T/e3.strachey" -o "$T/e.sti"

echo "== 2. prove"
if command -v z3 >/dev/null; then
    expect "traffic: bmc 20" "no failure within 20 ticks" "$B" prove "$T/traffic.sti" --bmc 20
    expect "traffic: 8-induction" "PROVED: 2 assert(s), 0 narrow obligation(s) hold in every reachable state (8-induction" "$B" prove "$T/traffic.sti" --induction 10
    expect "traffic_v1: counterexample" "FAILS at tick 7: assert x.served" "$B" prove "$T/traffic_v1.sti" --bmc 12
    expect "traffic_v1: not inductive" "UNKNOWN: not 4-inductive" "$B" prove "$T/traffic_v1.sti" --induction 4
    expect "fifo: 1-induction" "PROVED: 1 assert(s), 1 narrow obligation(s)" "$B" prove "$T/fifo.sti" --induction 2
else
    echo "  (no z3: prove skipped)"
fi

echo "== 3. Verilog and VHDL"
Y=${STRACHEY_YOSYS:-$(command -v yosys || true)}
if [ -n "$Y" ] && [ -x "$Y" ] && command -v verilator >/dev/null; then
    export STRACHEY_YOSYS=$Y
    "$B" verilog "$E/pwm.v" --top pwm -o "$T/pwm.strachey" --harness "$T/pwm_tb.cpp" >/dev/null 2>&1 &&
        "$B" compile "$T/pwm.strachey" -o "$T/pwm.sti" >/dev/null &&
        verilator --cc --exe --build -Wno-fatal -Wno-lint --x-initial 0 -CFLAGS "-I$ROOT/cpp/include" \
            --top-module pwm -Mdir "$T/pwm_obj" "$E/pwm.v" "$T/pwm_tb.cpp" -o vpwm >/dev/null 2>&1 ||
        bad "pwm: translate and build"
    if [ -x "$T/pwm_obj/vpwm" ]; then
        want="checksum ae5dd00a05dc25a4"
        [ "$("$T/pwm_obj/vpwm" --ticks 100000 --lanes 2 | csum)" = "$want" ] && ok "pwm: original RTL" || bad "pwm: original RTL"
        [ "$("$B" run "$T/pwm.sti" --ticks 100000 --lanes 2 | csum)" = "$want" ] && ok "pwm: translation" || bad "pwm: translation"
    fi
    "$B" verilog "$E/pwm.v" --top pwm --tie rst=0 -o "$T/pwm0.strachey" >/dev/null 2>&1 &&
        cat "$T/pwm0.strachey" "$E/pwm_check.strachey" >"$T/pwmc.strachey" &&
        "$B" compile "$T/pwmc.strachey" --top checked -o "$T/pwmc.sti" >/dev/null || bad "pwm_check: build"
    expect "pwm_check: run" "checksum 4c69c9add75b60da" "$B" run "$T/pwmc.sti" --ticks 200000 --lanes 4
    if command -v z3 >/dev/null; then
        expect "pwm_check: 1-induction" "PROVED: 3 assert(s), 0 narrow obligation(s) hold in every reachable state (1-induction" \
            "$B" prove "$T/pwmc.sti" --induction 4
    fi
    G=$(dirname "$Y")/ghdl
    if [ -x "$G" ]; then
        "$B" vhdl "$ROOT/tests/m7/count.vhd" --top count -o "$T/count.strachey" --harness "$T/count_tb.cpp" >/dev/null 2>&1 &&
            "$B" compile "$T/count.strachey" -o "$T/count.sti" >/dev/null &&
            (cd "$T" && "$G" --synth --out=verilog "$ROOT/tests/m7/count.vhd" -e count >count_ghdl.v 2>/dev/null) &&
            verilator --cc --exe --build -Wno-fatal -Wno-lint --x-initial 0 -CFLAGS "-I$ROOT/cpp/include" \
                --top-module count -Mdir "$T/count_obj" "$T/count_ghdl.v" "$T/count_tb.cpp" -o vcount >/dev/null 2>&1 ||
            bad "count.vhd: translate and build"
        want="checksum 712e0f399be7cc9a"
        [ "$("$T/count_obj/vcount" --ticks 50000 --lanes 2 | csum)" = "$want" ] && ok "count.vhd: GHDL's synthesis" || bad "count.vhd: GHDL's synthesis"
        [ "$("$B" run "$T/count.sti" --ticks 50000 --lanes 2 | csum)" = "$want" ] && ok "count.vhd: translation" || bad "count.vhd: translation"
    else
        echo "  (no ghdl beside $Y: VHDL skipped)"
    fi
else
    echo "  (no Yosys or Verilator: skipped)"
fi

if [ -n "${STRACHEY_DEVICE:-}" ]; then
    echo "== 4. the board ($STRACHEY_DEVICE)"
    for c in "traffic 100000 4 50c8e4b1150d5505" "gcd 1000000 4 e16ae64fae031f09" "pwm 100000 2 ae5dd00a05dc25a4" \
             "pwmc 200000 4 4c69c9add75b60da" "count 50000 2 712e0f399be7cc9a"; do
        set -- $c
        [ -f "$T/$1.sti" ] || continue
        [ "$("$B" run "$T/$1.sti" --ticks "$2" --lanes "$3" --device "$STRACHEY_DEVICE" | csum)" = "checksum $4" ] &&
            ok "$1: board" || bad "$1: board"
    done
fi

if [ "$fails" -eq 0 ]; then echo "manual: all passed"; else echo "manual: $fails failed"; exit 1; fi
