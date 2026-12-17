"""An independent model of examples/fifo.strachey: its memories as Python lists.

    python3 tests/m3/mem_ref.py TICKS LANES SEED      prints the golden checksum

The C++ front end turns each memory into registers, muxes and per-word write enables. This
model instead keeps arrays and states the memory semantics directly: a read sees the words
before this tick's writes, and writes apply in statement order. The stimulus and the checksum
are the reference interpreter's (strachey-0.1), so equal checksums mean equal outputs.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "strachey-0.1"))
from strachey.ref import M64, mix_output, stim  # noqa: E402
from strachey.types import BOOL, TInt  # noqa: E402

WORD, P8 = TInt(0, 255), TInt(0, 7)
INPUTS = [BOOL, BOOL, WORD, P8, P8, BOOL, P8, WORD]   # push, pop, d, wa, wb, we, ra, e


def run(ticks, lanes, seed):
    csum = 0
    for lane in range(lanes):
        buf, wp, rp, n, out = [0] * 16, 0, 0, 0, 0
        rf, last = [1, 2, 3, 5, 8, 13, 21, 34], 0
        for t in range(ticks):
            push, pop, d, wa, wb, we, ra, e = (stim(seed, t, i, lane, ty) for i, ty in enumerate(INPUTS))
            outs = [out, n, last]                      # registered outputs: this tick's state
            for k, v in enumerate(outs):
                csum = (csum + mix_output(t, k, lane, v)) & M64
            # fifo
            can_push, can_pop = push and n < 16, pop and n > 0
            assert not (n == 0 and can_pop)
            nbuf = list(buf)
            if can_push:
                nbuf[wp] = d
            nout = buf[rp] if can_pop else out          # reads the old contents
            buf, out = nbuf, nout
            wp = (wp + can_push) % 16
            rp = (rp + can_pop) % 16
            n = n + can_push - can_pop
            # register file: port a, then port b (b wins on a clash)
            nlast = rf[ra]
            nrf = list(rf)
            if we:
                nrf[wa] = d
            nrf[wb] = e
            rf, last = nrf, nlast
    return csum


if __name__ == "__main__":
    print(f"checksum {run(*map(int, sys.argv[1:4])):016x}")
