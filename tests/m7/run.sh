#!/usr/bin/env bash
# M7 acceptance: the HDL front end. A Verilog design goes through Yosys and `strachey verilog`
# to Strachey source; the translation must give the same checksum as the ORIGINAL RTL in
# Verilator, driven by a generated harness with the executors' stimulus and checksum
# (spec §4.4). Then the translation runs on the other executors like any image.
#
#   probe.v      every cell kind the translator handles: arithmetic, compares (signed too),
#                reductions, shifts (arithmetic too), case muxes, an asynchronous reset, a
#                memory with byte enables and initial contents
#   count.vhd    VHDL through ghdl-yosys-plugin, against GHDL's own synthesis in Verilator
#   pico_soc.v   picorv32 (rtl/third_party, ISC) running pico_prog.c from its RAM; the program
#                reads the stimulus from an input word, under random wait states. Its step is
#                larger than the AC701's engine holds: the loader splits it into pieces (split.hpp)
#                that run on several cores. Range recovery (ranges.hpp) narrows its registers;
#                the result is checked against the original RTL and its obligations proved by Z3
#   attention.sv examples/attention.sv: SystemVerilog, also against a reference model
#   ranges_fuzz  random processes in a translated design's style, through --ranges and split
#
# STRACHEY_DEVICE (e.g. /dev/ttyUSB0): picorv32 also runs on the AC701 itself.
# Yosys: STRACHEY_YOSYS, else ~/tools/oss-cad-suite's, else the PATH's. The RISC-V program is
# prebuilt (pico_prog.vh, by mkprog.sh), so no RISC-V toolchain is needed here.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
SIM=$ROOT/platform/verilator/build
ORACLE=$ROOT/formal/.lake/build/bin/strachey-oracle
HERE=$ROOT/tests/m7
PICO=$ROOT/rtl/third_party/picorv32/picorv32.v
if [ -z "${STRACHEY_YOSYS:-}" ]; then
    if [ -x "$HOME/tools/oss-cad-suite/bin/yosys" ]; then STRACHEY_YOSYS=$HOME/tools/oss-cad-suite/bin/yosys
    else STRACHEY_YOSYS=yosys; fi
fi
export STRACHEY_YOSYS
VERILATOR=${VERILATOR:-verilator}
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
sum() { { grep -o 'checksum [0-9a-f]*\|does not fit this engine: [^,]*' || true; } | head -1; }

# translate NAME TOP FILES...: the translation, its image, and the original RTL's harness
translate() {
    local n=$1 top=$2; shift 2
    "$B" verilog "$@" --top "$top" -o "$T/$n.strachey" --harness "$T/${n}_tb.cpp" 2>"$T/$n.report" ||
        { bad "$n: translation"; cat "$T/$n.report"; return 1; }
    "$B" compile "$T/$n.strachey" -o "$T/$n.sti" >/dev/null 2>&1 || { bad "$n: compile"; return 1; }
    "$VERILATOR" --cc --exe --build -O2 -Wno-fatal -Wno-lint --x-initial 0 --x-assign 0 \
        -MAKEFLAGS "CFG_CXXFLAGS_STD_NEWEST=-std=c++20 OBJCACHE=" -CFLAGS "-std=c++20 -O2 -I$ROOT/cpp/include" \
        -I"$HERE" --top-module "$top" -Mdir "$T/obj_$n" "$@" "$T/${n}_tb.cpp" >"$T/$n.vlog" 2>&1 ||
        { bad "$n: verilating the original"; tail -20 "$T/$n.vlog"; return 1; }
    cp "$T/obj_$n/V$top" "$T/rtl_$n"
    printf '  %s: %s nodes; %s\n' "$n" "$("$B" dump "$T/$n.sti" | grep -c '^  @')" "$(head -1 "$T/$n.report")"
}

# agree NAME ARGS: the translation on the host against the original RTL
agree() {
    local n=$1; shift
    local h r
    h=$({ "$B" run "$T/$n.sti" "$@" || true; } | sum)
    r=$({ "$T/rtl_$n" "$@" || true; } | sum)
    if [ -n "$h" ] && [ "$h" = "$r" ]; then ok "$n $*: host = original RTL ($h)"
    else bad "$n $*: host $h, original RTL $r"; fi
}

# also NAME EXECUTOR LABEL ARGS: another executor on the translation, against the host
also() {
    local n=$1 x=$2 label=$3; shift 3
    local h got
    h=$("$B" run "$T/$n.sti" "$@" | sum)
    got=$({ timeout 3600 "$x" "$T/$n.sti" "$@" 2>&1 || true; } | sum)
    if [ "$got" = "$h" ]; then ok "$n $*: $label = host"
    else bad "$n $*: $label gave '$got', host '$h'"; fi
}

# refuse NAME TEXT: a design the translator must refuse, with a message containing TEXT
refuse() {
    local n=$1 want=$2 msg
    if msg=$("$B" verilog "$T/$n.v" --top "$n" -o "$T/$n.strachey" 2>&1); then bad "$n: translated, should be refused"
    elif grep -q -- "$want" <<<"$msg"; then ok "$n refused: $(grep -o 'verilog: .*' <<<"$msg" | head -1)"
    else bad "$n: refused with '$msg', expected '$want'"; fi
}

echo "M7 HDL front end (Yosys: $("$STRACHEY_YOSYS" -V | cut -d' ' -f1-2))"
translate probe probe "$HERE/probe.v"
for seed in 1 2 3 4 5 6; do agree probe --ticks 2000 --lanes 4 --seed $seed; done
also probe "$ORACLE" "Lean oracle" --ticks 300 --lanes 2 --seed 7
also probe "$SIM/engine_sim_4" "engine RTL (4 cores)" --ticks 1000 --lanes 2 --seed 8
also probe "$SIM/engine_sim_tang20k" "engine RTL (Tang 20K)" --ticks 300 --lanes 1 --seed 9
# the M5 passes apply to a translation as to any design
if "$B" compile "$T/probe.strachey" --encode --tabulate -o "$T/probe_m5.sti" >/dev/null 2>&1; then
    h=$("$B" run "$T/probe.sti" --ticks 1000 --lanes 2 --seed 10 | sum)
    g=$("$B" run "$T/probe_m5.sti" --ticks 1000 --lanes 2 --seed 10 | sum)
    if [ "$g" = "$h" ]; then ok "probe --encode --tabulate: same checksum ($h)"; else bad "probe --encode --tabulate: $g, plain $h"; fi
else bad "probe --encode --tabulate: compile"; fi

translate pico pico_soc "$HERE/pico_soc.v" "$PICO"
for seed in 1 2 3; do agree pico --ticks 20000 --lanes 2 --seed $seed; done
# the program runs: the output register takes several values, and the core never traps
tr=$("$B" run "$T/pico.sti" --ticks 4000 --trace 4000 --seed 4 2>&1)
nout=$(grep -o 'out_data=[0-9]*' <<<"$tr" | sort -u | wc -l)
ntrap=$(grep -c 'trap=1' <<<"$tr" || true)
if [ "$nout" -ge 4 ] && [ "$ntrap" = 0 ]; then ok "pico: the program runs ($nout output values in 4000 cycles, no trap)"
else bad "pico: $nout output values, $ntrap trapping cycles"; fi
also pico "$ORACLE" "Lean oracle" --ticks 200 --lanes 1 --seed 5
# the AC701's engine holds 1,024 locals a template: the loader splits the step (1,641) in two
also pico "$SIM/engine_sim_ac701" "engine RTL (AC701, split by the loader)" --ticks 2000 --lanes 1 --seed 6
# ... and into more pieces, on more cores: three fit the AC701's code store, four the large build's
also pico "$SIM/engine_sim_ac701" "engine RTL (AC701, --pieces 4)" --ticks 2000 --lanes 1 --seed 6 --pieces 4
also pico "$SIM/engine_sim_ac701l" "engine RTL (AC701 large build, whole)" --ticks 2000 --lanes 1 --seed 6
also pico "$SIM/engine_sim_ac701l" "engine RTL (AC701 large build, --pieces 4)" --ticks 2000 --lanes 1 --seed 6 --pieces 4
# on the board itself, if STRACHEY_DEVICE names its serial port (either AC701 bitstream: the
# loader splits the step to fit, and --pieces 4 asks for one piece a core)
if [ -n "${STRACHEY_DEVICE:-}" ]; then
    printf '%s\n' '#!/bin/sh' 'sti=$1; shift' "exec \"$B\" run \"\$sti\" --device \"$STRACHEY_DEVICE\" \"\$@\"" > "$T/board"
    chmod +x "$T/board"
    also pico "$T/board" "the AC701 ($STRACHEY_DEVICE)" --ticks 20000 --lanes 2 --seed 6
    also pico "$T/board" "the AC701 ($STRACHEY_DEVICE)" --ticks 20000 --lanes 2 --seed 7 --pieces 4
fi
pl=$("$SIM/engine_sim_ac701" "$T/pico.sti" --ticks 1 --placement --pieces 4 2>&1 | head -1)
printf '  pico on the AC701, --pieces 4: %s\n' "$pl"
# split as an image (strachey split): an ordinary image, on the host and the Lean oracle
"$B" split "$T/pico.sti" --pieces 3 -o "$T/pico_split.sti" 2>/dev/null >/dev/null || bad "pico: strachey split"
h=$("$B" run "$T/pico.sti" --ticks 5000 --lanes 2 --seed 12 | sum)
g=$("$B" run "$T/pico_split.sti" --ticks 5000 --lanes 2 --seed 12 | sum)
if [ "$g" = "$h" ]; then ok "pico split into pieces (strachey split): host = unsplit ($h)"; else bad "pico split: $g, unsplit $h"; fi
also pico_split "$ORACLE" "Lean oracle" --ticks 100 --lanes 1 --seed 13

# range recovery (strachey ranges, compile --ranges): narrowed registers, a one-hot state as
# symbols, constants folded; the result against the ORIGINAL RTL, and its obligations proved
if "$B" compile "$T/pico.strachey" --ranges -o "$T/pico_r.sti" 2>"$T/pico_r.report" >/dev/null; then
    printf '  pico --ranges: %s nodes; %s; %s\n' "$("$B" dump "$T/pico_r.sti" | grep -c '^  @')" \
        "$(head -1 "$T/pico_r.report" | cut -d';' -f2- | sed 's/^ //')" "$(grep 'constant' "$T/pico_r.report" | sed 's/^ *//')"
    cp "$T/rtl_pico" "$T/rtl_pico_r"
    for seed in 1 2; do agree pico_r --ticks 20000 --lanes 2 --seed $seed; done
    also pico_r "$SIM/engine_sim_ac701" "engine RTL (AC701, split by the loader)" --ticks 1000 --lanes 1 --seed 14
    if command -v z3 >/dev/null; then
        pr=$(timeout 1200 "$B" prove "$T/pico_r.sti" --induction 1 2>&1 | tail -1)
        case "$pr" in *PROVED*) ok "pico --ranges: ${pr#*: }";; *) bad "pico --ranges, prove: $pr";; esac
    else echo "  (no z3: the range obligations are not proved)"; fi
else bad "pico --ranges: compile"; cat "$T/pico_r.report"; fi

# examples/attention.sv: one attention head in SystemVerilog (packed arrays, enums, functions,
# signed division), against the original RTL, an independent reference model, and the board
translate attention attention_top "$ROOT/examples/attention.sv"
for seed in 1 2 3; do agree attention --ticks 20000 --lanes 2 --seed $seed; done
also attention "$ORACLE" "Lean oracle" --ticks 500 --lanes 1 --seed 4
also attention "$SIM/engine_sim_ac701" "engine RTL (AC701)" --ticks 2000 --lanes 1 --seed 4
if out=$(python3 "$HERE/attention_ref.py" "$T/attention.sti" --binary "$B" --ticks 20000 --seed 5 2>&1); then ok "$(tail -1 <<<"$out")"
else bad "attention: reference model"; echo "$out" | tail -6; fi
if [ -n "${STRACHEY_DEVICE:-}" ]; then
    also attention "$T/board" "the AC701 ($STRACHEY_DEVICE)" --ticks 20000 --lanes 2 --seed 6
fi

# random processes in a translated design's style: plain, --ranges, --ranges --encode --tabulate,
# split, and (every fourth) the engine RTL at the AC701's sizes
if out=$(python3 "$HERE/ranges_fuzz.py" --binary "$B" --count 200 --sim "$SIM" 2>&1); then ok "$(tail -1 <<<"$out")"
else bad "ranges fuzz"; tail -12 <<<"$out"; fi

# VHDL, through ghdl-yosys-plugin; the reference is GHDL's own synthesis written as Verilog
GHDL=$(dirname "$(command -v "$STRACHEY_YOSYS")")/ghdl
if [ -x "$GHDL" ]; then
    "$B" vhdl "$HERE/count.vhd" --top count -o "$T/count.strachey" --harness "$T/count_tb.cpp" 2>"$T/count.report" &&
        "$B" compile "$T/count.strachey" -o "$T/count.sti" >/dev/null 2>&1 &&
        (cd "$T" && "$GHDL" --synth --out=verilog "$HERE/count.vhd" -e count >"$T/count_ghdl.v" 2>"$T/ghdl.log") &&
        "$VERILATOR" --cc --exe --build -O2 -Wno-fatal -Wno-lint --x-initial 0 --x-assign 0 \
            -MAKEFLAGS "CFG_CXXFLAGS_STD_NEWEST=-std=c++20 OBJCACHE=" -CFLAGS "-std=c++20 -O2 -I$ROOT/cpp/include" \
            --top-module count -Mdir "$T/obj_count" "$T/count_ghdl.v" "$T/count_tb.cpp" >"$T/count.vlog" 2>&1 &&
        cp "$T/obj_count/Vcount" "$T/rtl_count" || bad "count.vhd: translation, or GHDL's Verilog"
    if [ -x "$T/rtl_count" ]; then
        printf '  count (VHDL): %s nodes\n' "$("$B" dump "$T/count.sti" | grep -c '^  @')"
        for seed in 1 2 3; do agree count --ticks 2000 --lanes 3 --seed $seed; done
    fi
else
    echo "  (no ghdl beside $STRACHEY_YOSYS: VHDL skipped)"
fi

# what the translator refuses
cat >"$T/latch.v" <<'EOF'
module latch(input en, input [3:0] d, output reg [3:0] q);
    always @* if (en) q = d;
endmodule
EOF
cat >"$T/twoclk.v" <<'EOF'
module twoclk(input c1, input c2, input d, output reg a, output reg b);
    always @(posedge c1) a <= d;
    always @(posedge c2) b <= d;
endmodule
EOF
cat >"$T/fall.v" <<'EOF'
module fall(input clk, input d, output reg q);
    always @(negedge clk) q <= d;
endmodule
EOF
cat >"$T/wide.v" <<'EOF'
module wide(input clk, input [63:0] d, output reg [63:0] q);
    always @(posedge clk) q <= d + 1;
endmodule
EOF
refuse latch "is a latch"
refuse twoclk "more than one clock"
refuse fall "falling edge"
refuse wide "wider than 48 bits"

echo
if [ $fails = 0 ]; then echo "M7 HDL front end: all agree"; else echo "M7 HDL front end: $fails FAILED"; exit 1; fi
