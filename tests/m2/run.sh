#!/usr/bin/env bash
# M2 acceptance for the FPGA-resident prompt: a scripted session (prompt.cmds) gives the
# expected transcript (prompt.expected) on the simulated AC701 system and, if STRACHEY_DEVICE
# names the board's serial port, on the board. Golden-run checksums are also compared with the
# host reducer's. Only the load times ("in N us") are masked: they depend on the processor's
# memory timing only, but are not part of the semantics.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
SIM=${STRACHEY_UART_SIM:-$ROOT/platform/verilator/build/uart_sim}   # M6 runs other boards' systems
HERE=$ROOT/tests/m2
T=$(mktemp -d)
SIM_PID=
trap '[ -n "$SIM_PID" ] && kill $SIM_PID 2>/dev/null; rm -rf "$T"' EXIT
fails=0
norm() { sed -E -e 's/ in [0-9]+ us:/ in N us:/' -e "s|$T/|\$T/|g"; }

# an image that is not built in, sent with !put
mkdir -p "$T/build"
(cd "$ROOT/strachey-0.1" && python3 -m strachey compile examples/rns_mac.strachey -o "$T/rns_mac.sg" >/dev/null)
"$B" compile "$T/rns_mac.sg" -o "$T/build/rns_mac.sti" >/dev/null
"$B" compile "$ROOT/examples/fifo.strachey" -o "$T/build/fifo.sti" >/dev/null   # memories (image 0.2)
"$B" compile "$ROOT/examples/crc.strachey" --top crc_tab -o "$T/build/crc.sti" >/dev/null   # tables (0.3)
sed "s|!put build/|!put $T/build/|" "$HERE/prompt.cmds" > "$T/prompt.cmds"

check() {   # name transcript
    norm < "$2" > "$T/$1.norm"
    if diff -u "$HERE/prompt.expected" "$T/$1.norm" > "$T/$1.diff"; then
        echo "  ok    $1: transcript as expected ($(grep -c '^strachey> ' "$T/$1.norm") commands)"
    else
        echo "  FAIL  $1: transcript differs"; head -40 "$T/$1.diff"; fails=$((fails + 1))
    fi
}

echo "M2: the FPGA-resident prompt"
"$SIM" --max-seconds 1200 > "$T/sim.log" 2>&1 &
SIM_PID=$!
for _ in $(seq 50); do grep -q '^PTY' "$T/sim.log" 2>/dev/null && break; sleep 0.1; done
PTY=$(awk '/^PTY/{print $2}' "$T/sim.log")
"$B" script "$T/prompt.cmds" --device "$PTY" > "$T/sim.txt" || { echo "simulator log:"; cat "$T/sim.log"; exit 1; }
if [ -n "${STRACHEY_KEEP:-}" ]; then cp "$T/sim.txt" "$STRACHEY_KEEP"; exit 0; fi   # M6 compares it itself
if [ "${STRACHEY_UPDATE:-}" = 1 ]; then norm < "$T/sim.txt" > "$HERE/prompt.expected"; echo "  updated prompt.expected"; fi
check verilator "$T/sim.txt"
if [ -n "${STRACHEY_DEVICE:-}" ]; then
    "$B" script "$T/prompt.cmds" --device "$STRACHEY_DEVICE" > "$T/board.txt"
    check ac701 "$T/board.txt"
fi

# every golden run at the prompt agrees with the host reducer on the same image
awk '/^strachey> load /{img=$3} /^checksum /{print img, $3, $4, $5, $2}' "$T/sim.txt" |
while read -r img t l s sum; do
    case $img in
        rnsmac) file=$T/build/rns_mac.sti ;;
        fifo) file=$T/build/fifo.sti ;;
        crc) file=$T/build/crc.sti ;;
        m6split) file=$ROOT/firmware/build/demos/mod6.sti ;;   # made at the prompt: must behave as mod6
        machs) file=$ROOT/firmware/build/demos/machines.sti ;;  # must behave as machines
        endser) continue ;;                                     # a regex made at the prompt: no host file
        *) file=$ROOT/firmware/build/demos/$img.sti ;;
    esac
    host=$("$B" run "$file" --ticks "${t#*=}" --lanes "${l#*=}" --seed "${s#*=}" | grep -o "checksum [0-9a-f]*")
    if [ "$host" = "checksum $sum" ]; then echo "  ok    $img [$t $l $s]: prompt checksum $sum = host"
    else echo "  FAIL  $img [$t $l $s]: prompt $sum, host $host"; echo x >> "$T/fails"; fi
done
# every Lean certificate the FPGA printed (`cert`) checks, with standard axioms only
LAKE=${LAKE:-$HOME/.elan/bin/lake}
if [ -x "$LAKE" ]; then
    awk -v d="$T" '/^strachey> cert$/{n++; f=d "/cert" n ".lean"; on=1; next} /^strachey> /{on=0} on{print > f}' "$T/sim.txt"
    for f in "$T"/cert*.lean; do
        [ -f "$f" ] || continue
        ns=$(grep -o 'namespace Cert\.[A-Za-z0-9_]*' "$f" | head -1 | cut -d' ' -f2)
        { cat "$f"; echo; echo "#print axioms $ns.decomposition"; } > "$f.chk"
        out=$(cd "$ROOT/formal" && "$LAKE" env lean "$f.chk" 2>&1) || true
        if grep -q "depends on axioms: \[propext\]" <<<"$out" && ! grep -qE "error|sorry" <<<"$out"; then
            echo "  ok    $ns: the FPGA's certificate checks in Lean (axioms: propext)"
        else echo "  FAIL  $ns: certificate does not check"; echo "$out" | head -5; echo x >> "$T/fails"; fi
    done
fi
[ -f "$T/fails" ] && fails=$((fails + $(wc -l < "$T/fails")))
[ $fails -eq 0 ] && echo "M2 prompt: all agree" || { echo "M2 prompt: $fails failure(s)"; exit 1; }
