"""An independent model of examples/bits.strachey with Python's own bit operators.

    python3 tests/m3/bits_ref.py TICKS LANES SEED      prints the golden checksum
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "strachey-0.1"))
from strachey.ref import M64, mix_output, stim  # noqa: E402
from strachey.types import TInt  # noqa: E402

INPUTS = [TInt(0, 255), TInt(0, 255), TInt(0, 9)]   # x, y, s (Bits[8] is carried as 0..255)


def run(ticks, lanes, seed):
    csum = 0
    for lane in range(lanes):
        lfsr = 1
        for t in range(ticks):
            x, y, s = (stim(seed, t, i, lane, ty) for i, ty in enumerate(INPUTS))
            outs = [x & y, x | y, x ^ y, ~x & 0xFF, (x << 3) & 0xFF, (y >> s) & 0xFF,
                    (x >> 3) & 0xF, (y >> (s % 8)) & 1, ((x & 0xF) << 8) | y,
                    (x + y * 3) & 0xFF, lfsr]
            for k, v in enumerate(outs):
                csum = (csum + mix_output(t, k, lane, v)) & M64
            lfsr = (lfsr >> 1) ^ (0xB400 if lfsr & 1 else 0)
    return csum


if __name__ == "__main__":
    print(f"checksum {run(*map(int, sys.argv[1:4])):016x}")
