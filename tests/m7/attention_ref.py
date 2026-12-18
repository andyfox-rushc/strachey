"""A reference model for examples/attention.sv, at the level of the algorithm, not of its RTL.

    python3 tests/m7/attention_ref.py x.sti [--ticks N] [--seed S] [--binary strachey]

Runs the translated design with `strachey run --trace` and reads each cycle's inputs and
outputs. From the inputs alone it keeps the cache (the tokens written while idle), and for each
query accepted it predicts the result and the cycle it appears (2 * tokens + 2 cycles later):

    s_i = q . k_i,  m = max s_i,  w_i = table[(m - s_i) >> SH]  (0 past the table),
    out[d] = trunc(sum_i w_i v_i[d] / sum_i w_i)

Every result must be the prediction, and `busy` and `out_valid` must hold exactly when
predicted. The script also reports how far the fixed-point result is from exact softmax
attention, softmax(s / T) . v with the table's own temperature (T = 2^(SH+1) / ln 2).
"""
import argparse
import math
import os
import re
import subprocess
import sys

D, L, W, SH = 4, 8, 8, 12
TABLE = [255, 180, 128, 90, 64, 45, 32, 23, 16, 11, 8, 6, 4, 3, 2, 1]


def elems(x):  # a packed [D-1:0][W-1:0] word as signed elements, d = 0 first
    out = []
    for d in range(D):
        e = (x >> (W * d)) & ((1 << W) - 1)
        out.append(e - (1 << W) if e >> (W - 1) else e)
    return out


def tdiv(a, b):  # Verilog's signed /: toward zero
    q = abs(a) // abs(b)
    return -q if (a < 0) != (b < 0) else q


def attend(q, cache):
    s = [sum(a * b for a, b in zip(q, k)) for k, _ in cache]
    m = max(s)
    w = [TABLE[(m - x) >> SH] if (m - x) >> SH < len(TABLE) else 0 for x in s]
    tot = sum(w)
    out = [tdiv(sum(wi * v[d] for wi, (_, v) in zip(w, cache)), tot) for d in range(D)]
    # exact softmax with the same temperature: the table is 2^(-k/2), k = gap >> SH
    t = 2 ** (SH + 1) / math.log(2)
    e = [math.exp((x - m) / t) for x in s]
    exact = [sum(ei * v[d] for ei, (_, v) in zip(e, cache)) / sum(e) for d in range(D)]
    return out, exact


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("sti")
    ap.add_argument("--ticks", type=int, default=20000)
    ap.add_argument("--seed", type=int, default=1)
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument("--binary", default=os.path.join(here, "..", "..", "cpp", "build", "strachey"))
    a = ap.parse_args()
    tr = subprocess.run([a.binary, "run", a.sti, "--ticks", str(a.ticks), "--lanes", "1", "--seed", str(a.seed),
                         "--trace", str(a.ticks)], capture_output=True, text=True, check=True).stdout
    rows = []
    for line in tr.splitlines():
        if line.startswith("tick "):
            rows.append({k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", line)})
    outname = next(k for k in rows[0] if k.endswith("out") and k != "out_valid")

    cache, wptr = [None] * L, 0
    count = 0
    busy_until = -1          # the block is busy for ticks < busy_until
    expect = {}              # tick -> predicted result
    bad, results, errs = 0, 0, []
    for t, r in enumerate(rows):
        # outputs at tick t: registers after tick t-1
        busy = t < busy_until
        if r["busy"] != int(busy):
            bad += 1
            if bad <= 5:
                print(f"tick {t}: busy {r['busy']}, predicted {int(busy)}")
        if r["out_valid"] != int(t in expect):
            bad += 1
            if bad <= 5:
                print(f"tick {t}: out_valid {r['out_valid']}, predicted {int(t in expect)}")
        elif t in expect:
            results += 1
            got = elems(r[outname])
            want, exact = expect.pop(t)
            if got != want:
                bad += 1
                if bad <= 5:
                    print(f"tick {t}: out {got}, predicted {want}")
            errs += [abs(g - x) for g, x in zip(got, exact)]
        # inputs at tick t act at its end
        rst = t < 4 or r["rst_sel"] == 0
        if rst:
            count, wptr, busy_until = 0, 0, -1
            expect = {k: v for k, v in expect.items() if k <= t}
        elif not busy:
            if r["kv_valid"]:
                cache[wptr] = (elems(r["k_in"]), elems(r["v_in"]))
                wptr = (wptr + 1) % L
                count = min(count + 1, L)
            elif r["q_valid"] and count:
                done = t + 2 * count + 2
                expect[done] = attend(elems(r["q_in"]), cache[:count])
                busy_until = done
    print(f"attention reference: {results} results over {len(rows)} cycles, "
          f"{'all as predicted' if bad == 0 else f'{bad} mismatches'}; "
          f"against exact softmax attention: mean error {sum(errs) / max(1, len(errs)):.2f}, "
          f"max {max(errs, default=0):.2f} (output units; values span -128..127)")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
