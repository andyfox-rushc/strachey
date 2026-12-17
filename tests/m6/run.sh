#!/usr/bin/env bash
# M6 acceptance in simulation: the same images and the same prompt session on each board's
# configuration of the engine (the RTL is the same; only memory sizes, core count, background
# units, divider radix and clock differ). Until the boards are attached, each board is its
# Verilator model with exactly the parameters of its top (platform/verilator/Makefile: DE10, TANG):
#
#   DE10-Nano (Cyclone V)        the full system (monitor and prompt) on a pseudo-terminal: M2's
#                                session gives M2's transcript, once the engine's size and clock
#                                are masked (boardnorm.sed), and every image gives the host's
#                                checksum over the host link
#   Tang Primer 20K (Gowin GW2A) the engine alone (no room for the monitor's 256 KiB): every image
#                                gives the host's checksum, or is refused at load time because the
#                                board's memories are too small (listed; never a wrong answer)
#
# STRACHEY_DE10=/dev/ttyUSBn and STRACHEY_TANG=/dev/ttyUSBn run the same checks on the boards.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
SIM=$ROOT/platform/verilator/build
PROTO=$ROOT/strachey-0.1
HERE=$ROOT/tests/m6
T=$(mktemp -d)
UART_PID=
trap '[ -n "$UART_PID" ] && kill $UART_PID 2>/dev/null; rm -rf "$T"' EXIT
fails=0
ok()  { printf '  ok    %s\n' "$1"; }
bad() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
sum() { { grep -o 'checksum [0-9a-f]*\|FAILED at tick [0-9]* lane [0-9]*\|does not fit this engine: [^,]*' || true; } | head -1; }
py()  { (cd "$PROTO" && python3 -m strachey "$@"); }

# ---- the images: M1's, and every system of the examples as written and as M5 optimises them
for src in "$PROTO"/examples/{counter,traffic,fir,rns_mac}.strachey; do
    ex=$(basename "$src" .strachey)
    py compile "$src" -o "$T/$ex.sg" >/dev/null && "$B" compile "$T/$ex.sg" -o "$T/m1_$ex.sti" >/dev/null
done
python3 "$PROTO/examples/gen_ring.py" 12 3 > "$T/ring.strachey"
py compile "$T/ring.strachey" -o "$T/ring.sg" >/dev/null && "$B" compile "$T/ring.sg" -o "$T/m1_ring.sti" >/dev/null
for src in "$ROOT"/examples/*.strachey; do
    for top in $(grep -oE '^system [a-z_0-9]+' "$src" | awk '{print $2}'); do
        "$B" compile "$src" --top "$top" -o "$T/$top.sti" >/dev/null 2>&1 || { bad "$top: does not compile"; continue; }
        "$B" compile "$src" --top "$top" --encode --tabulate -o "$T/${top}_m5.sti" >/dev/null 2>&1 || true
    done
done
images=$(cd "$T" && ls *.sti | sed 's/\.sti$//')
args="--ticks 100 --lanes 2 --seed 4"
declare -A ref
for im in $images; do ref[$im]=$("$B" run "$T/$im.sti" $args --threads 1 | sum) || true; done
echo "M6: $(wc -w <<< "$images") images (M1's, the examples' systems, and the examples encoded and tabulated)"

# ---- Tang Primer 20K
board() {   # name runner...: every image, against the host
    local name=$1; shift
    local agree=0 refused="" wrong=""
    for im in $images; do
        got=$("$@" "$T/$im.sti" $args 2>&1 | sum) || true   # a refused image exits non-zero
        if [[ "$got" == "${ref[$im]}" ]]; then agree=$((agree + 1))
        elif [[ "$got" == "does not fit"* ]]; then refused="$refused $im (${got#does not fit this engine: })"
        else wrong="$wrong $im(host '${ref[$im]}', board '$got')"; fi
    done
    if [ -n "$wrong" ]; then bad "$name: differs from the host on:$wrong"
    else ok "$name: $agree images give the host's checksum or failure${refused:+; refused as too large:$refused}"; fi
}
tang_sim() { "$SIM/engine_sim_tang20k" "$@"; }
board "Tang Primer 20K (simulated)" tang_sim
if [ -n "${STRACHEY_TANG:-}" ]; then
    tang_dev() { local im=$1; shift; "$B" run "$im" --device "$STRACHEY_TANG" "$@"; }
    board "Tang Primer 20K (board)" tang_dev
fi

# ---- DE10-Nano: the prompt session, then the images over its host link
STRACHEY_UART_SIM=$SIM/uart_sim_de10nano STRACHEY_KEEP=$T/de10.txt "$ROOT/tests/m2/run.sh" > "$T/m2.log" 2>&1 \
    || { cat "$T/m2.log"; bad "DE10-Nano (simulated): the prompt session did not run"; }
norm() { sed -E -e 's/ in [0-9]+ us:/ in N us:/' -e 's|/tmp/tmp\.[A-Za-z0-9]+/|$T/|g' | sed -E -f "$HERE/boardnorm.sed"; }
if [ -f "$T/de10.txt" ]; then
    if diff -u <(sed -E -f "$HERE/boardnorm.sed" "$ROOT/tests/m2/prompt.expected") <(norm < "$T/de10.txt") > "$T/de10.diff"; then
        ok "DE10-Nano (simulated): M2's session gives M2's transcript ($(grep -c '^strachey> ' "$T/de10.txt") commands; $(sed -E -f "$HERE/boardnorm.sed" "$ROOT/tests/m2/prompt.expected" | diff - "$ROOT/tests/m2/prompt.expected" | grep -c '^>') of $(wc -l < "$ROOT/tests/m2/prompt.expected") lines are sizes or times, masked)"
    else bad "DE10-Nano (simulated): the transcript differs"; head -30 "$T/de10.diff"; fi
fi
"$SIM/uart_sim_de10nano" --max-seconds 1800 > "$T/uart.log" 2>&1 &
UART_PID=$!
for _ in $(seq 50); do grep -q '^PTY' "$T/uart.log" && break; sleep 0.1; done
PTY=$(awk '/^PTY/{print $2}' "$T/uart.log")
de10_sim() { local im=$1; shift; STRACHEY_TIMEOUT_MS=120000 "$B" run "$im" --device "$PTY" "$@"; }
board "DE10-Nano (simulated)" de10_sim
if [ -n "${STRACHEY_DE10:-}" ]; then
    de10_dev() { local im=$1; shift; "$B" run "$im" --device "$STRACHEY_DE10" "$@"; }
    board "DE10-Nano (board)" de10_dev
fi

if ((fails)); then echo "M6: $fails FAIL"; exit 1; fi
echo "M6 boards: all agree"
