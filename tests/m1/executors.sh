#!/usr/bin/env bash
# M1 acceptance: the SAME .sti file gives identical checksums on every executor
# (docs/plan.md, M1):
#   host     C++ graph reducer, 1 and 4 threads            cpp/build/strachey run
#   lean     the Lean oracle (the definitional semantics)   formal/.lake/build/bin/strachey-oracle
#   rtl-N    the engine RTL in Verilator, N = 1, 2, 4 cores platform/verilator/build/engine_sim_N
#   uart     the engine behind its UART bridge on a pty, driven by libstracheydev over the serial
#            protocol (the board path, simulated)        platform/verilator/build/uart_sim
#   gowin    the Gowin gate-level netlist (Yosys synth_gowin), if built (make -C platform/gowin netsim)
#   ac701    the board, if STRACHEY_DEVICE names its serial port (e.g. /dev/ttyUSB0)
# Failures (an assert, a narrow obligation) must be reported identically too.
# The simulated board (uart_sim) is far slower than a real one: its reads may wait long.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
ORACLE=$ROOT/formal/.lake/build/bin/strachey-oracle
SIM=$ROOT/platform/verilator/build
NET=$ROOT/platform/gowin/build/engine_netsim
PROTO=$ROOT/strachey-0.1
T=$(mktemp -d)
UART_PID=
trap '[ -n "$UART_PID" ] && kill $UART_PID 2>/dev/null; rm -rf "$T"' EXIT
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
sum() { grep -o 'checksum [0-9a-f]*\|FAILED at tick [0-9]* lane [0-9]*' | head -1; }
py()  { (cd "$PROTO" && python3 -m strachey "$@"); }

# the images
for src in "$PROTO"/examples/{counter,traffic,fir,rns_mac}.strachey "$ROOT/examples/mac.strachey"; do
    ex=$(basename "$src" .strachey)
    py compile "$src" -o "$T/$ex.sg" >/dev/null && "$B" compile "$T/$ex.sg" -o "$T/$ex.sti" >/dev/null
done
"$B" decompose "$T/mac.sg" --inst u --by 7,11,13 -o "$T/mac_rns.sg" 2>/dev/null && "$B" compile "$T/mac_rns.sg" -o "$T/mac_rns.sti" >/dev/null
python3 "$PROTO/examples/gen_ring.py" 12 3 > "$T/ring.strachey"
py compile "$T/ring.strachey" -o "$T/ring.sg" >/dev/null && "$B" compile "$T/ring.sg" -o "$T/ring.sti" >/dev/null
cat > "$T/nar.strachey" <<'EOF'
proc acc(a: Int[0..7]) -> (s: Int[0..20]) {
  reg x: Int[0..20] = 0
  next x = narrow<Int[0..20]>(x + a)
  s = x
}
system top(a: Int[0..7]) -> (s: Int[0..20]) {
  inst u = acc(a)
  s = u.s
}
EOF
py compile "$T/nar.strachey" -o "$T/nar.sg" >/dev/null && "$B" compile "$T/nar.sg" -o "$T/nar.sti" >/dev/null
# M3: memories (compiled straight from source by the C++ front end)
"$B" compile "$ROOT/examples/fifo.strachey" -o "$T/fifo.sti" >/dev/null
"$B" compile "$ROOT/examples/bits.strachey" -o "$T/bits.sti" >/dev/null
"$B" compile "$ROOT/examples/mac_split.strachey" -o "$T/mac_split.sti" >/dev/null

if [ -x "$SIM/uart_sim" ]; then
    "$SIM/uart_sim" --max-seconds 900 > "$T/uart.log" 2>&1 &
    UART_PID=$!
    for _ in $(seq 50); do grep -q '^PTY' "$T/uart.log" && break; sleep 0.1; done
    PTY=$(awk '/^PTY/{print $2}' "$T/uart.log")
fi

check() {   # $1 image, $2 run args
    local im=$1 args=$2 name ref got line
    name=$(basename "$im" .sti)
    ref=$("$B" run "$im" $args --threads 1 | sum)
    line="$name [$args] $ref:"
    local fail=0
    want() { if [[ "$2" == "$ref" ]]; then line="$line $1"; else line="$line $1=MISMATCH('$2')"; fail=1; fi; }
    want host4 "$("$B" run "$im" $args --threads 4 | sum)"
    want lean "$("$ORACLE" "$im" $args | sum)"
    for c in 1 2 4; do want "rtl$c" "$("$SIM/engine_sim_$c" "$im" $args | sum)"; done
    if [ -n "${PTY:-}" ]; then want uart "$(STRACHEY_TIMEOUT_MS=60000 "$B" run "$im" --device "$PTY" $args | sum)"; fi
    if [ -n "${STRACHEY_DEVICE:-}" ]; then want ac701 "$("$B" run "$im" --device "$STRACHEY_DEVICE" $args | sum)"; fi
    if [ -x "$NET" ] && [ "${3:-}" = net ]; then want gowin "$("$NET" "$im" $args | sum)"; fi
    if ((fail)); then bad "$line"; else ok "$line"; fi
}

echo "M1: one .sti, every executor"
for ex in counter traffic fir rns_mac mac mac_rns ring fifo bits mac_split; do check "$T/$ex.sti" "--ticks 150 --lanes 2 --seed 3"; done
for ex in counter mac_rns; do check "$T/$ex.sti" "--ticks 30 --seed 11" net; done
echo "M1: failures are reported identically"
check "$T/nar.sti" "--ticks 50"
# a design whose assert fails: rns_mac with ref decomposed and a wrong CRT coefficient in its monitor
"$B" decompose "$T/rns_mac.sg" --inst ref --by 7,11,13 -o "$T/rns2.sg" 2>/dev/null
awk '/^proc monitor__via_ref/{m=1} m && !d && /const int\[924,924\] 924/{sub(/\[924,924\] 924/,"[923,923] 923"); d=1} {print}' "$T/rns2.sg" > "$T/rns_bad.sg"
"$B" compile "$T/rns_bad.sg" -o "$T/rns_bad.sti" >/dev/null && check "$T/rns_bad.sti" "--ticks 50"

if ((fails)); then echo "M1 executors: $fails FAILED"; exit 1; fi
echo "M1 executors: all agree"
