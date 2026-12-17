#!/usr/bin/env bash
# M4 benchmarks: ticks per second of the single-thread host reducer and of the engine.
#
# The engine's figures come from the cycle-exact Verilator model at a nominal clock
# (STRACHEY_MHZ, default 80, the AC701 build's clock), so they are what the board does,
# as M1's board run confirmed. Every run also checks that the engine's checksum equals the
# host's: a faster engine that gives a different answer is not a result.
#
#   tests/m4/bench.sh [core counts...]     default: 1 2 4
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=$ROOT/cpp/build/strachey
SIM=$ROOT/platform/verilator/build
PROTO=$ROOT/strachey-0.1
MHZ=${STRACHEY_MHZ:-80}
CORES=("$@"); [ ${#CORES[@]} -gt 0 ] || CORES=(1 2 4)
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT

for ex in counter traffic fir rns_mac; do "$B" compile "$PROTO/examples/$ex.strachey" -o "$T/$ex.sti" >/dev/null; done
for ex in mac machines fifo bits mac_split histogram; do "$B" compile "$ROOT/examples/$ex.strachey" -o "$T/$ex.sti" >/dev/null; done
python3 "$PROTO/examples/gen_ring.py" 64 3 > "$T/ring64.strachey"
"$B" compile "$T/ring64.strachey" -o "$T/ring64.sti" >/dev/null

# design: engine ticks, host ticks
DESIGNS=(ring64:400:20000 mac_split:2000:200000 fir:2000:200000 rns_mac:2000:200000
         traffic:2000:200000 machines:2000:200000 fifo:2000:200000 bits:2000:200000
         histogram:2000:200000)

hdr="| design | nodes/tick | host, 1 thread |"; sep="|---|---|---|"
for c in "${CORES[@]}"; do hdr="$hdr engine, $c core$([ "$c" = 1 ] || echo s) |"; sep="$sep---|"; done
hdr="$hdr cycles/node (1 core) |"; sep="$sep---|"
echo "$hdr"; echo "$sep"
bad=0
for d in "${DESIGNS[@]}"; do
    IFS=: read -r name et ht <<<"$d"
    im=$T/$name.sti
    h=$("$B" run "$im" --ticks "$ht" --threads 1)
    secs=$(sed -n 's/.* \([0-9.]*\)s$/\1/p' <<<"$h")
    red=$(sed -n 's/.*reductions=\([0-9]*\).*/\1/p' <<<"$h")
    hps=$(python3 -c "print(f'{$ht/max($secs,1e-6):,.0f}')")
    npt=$(python3 -c "print(round($red/$ht))")
    ref=$("$B" run "$im" --ticks "$et" --threads 1 | grep -o 'checksum [0-9a-f]*')
    line="| $name | $npt | $hps |"; cpn=""
    for c in "${CORES[@]}"; do
        out=$("$SIM/engine_sim_$c" "$im" --ticks "$et" --mhz "$MHZ")
        got=$(grep -o 'checksum [0-9a-f]*' <<<"$out")
        [ "$got" = "$ref" ] || { echo "MISMATCH $name on $c cores: $got vs $ref" >&2; bad=1; }
        tps=$(sed -n 's/.* \([0-9]*\) ticks\/s.*/\1/p' <<<"$out")
        line="$line $(python3 -c "print(f'{$tps:,}')") |"
        if [ "$c" = 1 ]; then
            cyc=$(sed -n 's/.*cycles=\([0-9]*\).*/\1/p' <<<"$out")
            cpn=$(python3 -c "print(f'{$cyc/($npt*$et):.1f}')")
        fi
    done
    echo "$line ${cpn:--} |"
done
exit $bad
