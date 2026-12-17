"""Host driver for the Strachey FPGA overlay over its UART bridge.

Works with the AC701 board (USB-UART port; a COM port on Windows, /dev/ttyUSB*
on Linux) and with the UART-level RTL simulation (fpga/sim/strachey_uart_sim, which
exposes a pseudo-terminal).  Everything goes through the overlay's register
bus (see fpga/rtl/strachey_overlay.v for the address map):

  load(image)   instruction memories, register-file constants, I/O tables
  run(...)      per lane: reset register state, start N ticks, poll until
                done, collect checksum / trace / counters / failure

The checksum is the same function strachey/ref.py and runtime/stracheyrun compute, so
a board run is checked bit for bit against the reference semantics.
"""
from __future__ import annotations

import struct
import time

from .overlay import Image, Instr, pack_instr
from .ref import M64, splitmix64

CTRL, STATUS, NTICKS, SEED, TICK, CSUM, FAIL_INFO, FAIL_TICK, NIN, NOUT, TRACE_N, \
    CYC_COMPUTE, CYC_TOTAL, CYC_MAXTICK, CONFIG, MAGIC = range(16)
MAGIC_VALUE = 0x5354524100010000          # "STRA", version 1.0


def A(region, pe=0, low=0):
    return (region << 22) | (pe << 16) | low


class BoardError(Exception):
    pass


class UartBus:
    """64-bit register bus over the bridge protocol ('W', 'R', 'P')."""

    def __init__(self, port, baud=115200, timeout=3.0):
        import serial          # pyserial
        self.s = serial.Serial(port, baud, timeout=timeout)
        self.pending = bytearray()
        self.sync()

    def sync(self):
        self.pending.clear()
        self.s.reset_input_buffer()
        for _ in range(3):
            self.s.write(b"P")
            if self.s.read(1) == b"p":
                time.sleep(0.05)
                self.s.reset_input_buffer()
                return
        raise BoardError("no reply from the overlay's UART bridge (wrong port, baud, "
                         "or the bitstream is not loaded)")

    def write(self, addr, data):
        self.pending += b"W" + struct.pack("<IQ", addr, data & M64)
        if len(self.pending) >= 4096:
            self.flush()

    def flush(self):
        if self.pending:
            self.s.write(bytes(self.pending))
            self.s.flush()                    # wait until transmitted
            self.pending.clear()

    def read(self, addr):
        self.flush()
        self.s.write(b"R" + struct.pack("<I", addr))
        d = self.s.read(8)
        if len(d) != 8:
            raise BoardError(f"read of 0x{addr:07x} timed out")
        return struct.unpack("<Q", d)[0]

    def close(self):
        self.flush()
        self.s.close()


class Overlay:
    def __init__(self, bus):
        self.bus = bus
        if bus.read(A(0, 0, MAGIC)) != MAGIC_VALUE:
            raise BoardError("device does not identify as a Strachey overlay")
        c = bus.read(A(0, 0, CONFIG))
        self.npe, self.width = (c >> 32) & 0xFFFF, (c >> 16) & 0xFFFF
        self.aw, self.iw = (c >> 8) & 0xFF, c & 0xFF
        self.img = None

    def describe(self):
        return f"{self.npe} PEs, {self.width}-bit, {1 << self.aw} slots, {1 << self.iw} instrs per PE"

    def load(self, img: Image):
        b, cfg = self.bus, img.cfg
        if cfg.npe > self.npe or cfg.width != self.width or cfg.aw != self.aw:
            raise BoardError(f"image was compiled for {cfg.npe} PEs, W={cfg.width}, AW={cfg.aw}; "
                             f"the overlay has {self.describe()}: recompile with "
                             f"--npe {self.npe} --width {self.width} --aw {self.aw} --iw {self.iw}")
        for p in range(self.npe):
            prog = img.programs[p] if p < len(img.programs) else [Instr("END")]
            if len(prog) > (1 << self.iw):
                raise BoardError(f"PE {p}: {len(prog)} instructions exceed IMEM ({1 << self.iw})")
            for i, ins in enumerate(prog):
                w = pack_instr(ins, self.aw, self.width)
                for part in range(3):
                    b.write(A(5, p, (i << 2) | part), (w >> (64 * part)) & M64)
        for p, a, v in img.preload:
            b.write(A(4, p, a), v)
        for e, (k, p, a, lo, span) in enumerate(img.inputs):
            for f, v in enumerate((p, a, lo, span)):
                b.write(A(1, 0, (e << 3) | f), v)
            b.write(A(1, 0, (e << 3) | 5), int(span & (span - 1) == 0))
        for e, (k, p, a, flag, _) in enumerate(img.outputs):
            for f, v in enumerate((p, a, flag)):
                b.write(A(2, 0, (e << 3) | f), v)
        b.write(A(0, 0, NIN), len(img.inputs))
        b.write(A(0, 0, NOUT), len(img.outputs))
        b.flush()
        self.img = img

    def run(self, ticks, lanes=1, seed=1, trace=0, poll=0.002):
        b, img = self.bus, self.img
        b.write(A(0, 0, SEED), seed)
        b.write(A(0, 0, NTICKS), ticks)
        b.write(A(0, 0, CTRL), 4)                       # clear checksum and counters
        tr = []
        t0 = time.perf_counter()
        for lane in range(lanes):
            for p, a, v in img.reginit:
                b.write(A(4, p, a), v)
                b.write(A(4, p, a ^ 1), 0)
            for e, (k, *_rest) in enumerate(img.inputs):
                b.write(A(1, 0, (e << 3) | 4), splitmix64((k ^ splitmix64(lane)) & M64))
            for e, (k, *_rest) in enumerate(img.outputs):
                b.write(A(2, 0, (e << 3) | 3),
                        splitmix64((k ^ splitmix64((lane ^ 0x5157) & M64)) & M64))
            b.write(A(0, 0, TRACE_N), trace if lane == 0 else 0)
            b.write(A(0, 0, CTRL), 2)                   # reset tick / parity / failure
            b.write(A(0, 0, CTRL), 1)                   # start
            while b.read(A(0, 0, STATUS)) & 1:
                time.sleep(poll)
            st = b.read(A(0, 0, STATUS))
            if st & 8:
                fi = b.read(A(0, 0, FAIL_INFO))
                name = img.fails.get(fi & 0xFFFF, "?")
                return {"fail": f"{name} failed at tick {b.read(A(0, 0, FAIL_TICK))}, "
                                f"lane {lane} (PE {(fi >> 16) & 0xFFFF})"}
            if lane == 0:
                n = len(img.outputs)
                for t in range(min(trace, ticks)):
                    tr.append([self._signed(b.read(A(3, 0, t * n + k))) for k in range(n)])
        wall = time.perf_counter() - t0
        return {"checksum": b.read(A(0, 0, CSUM)), "trace": tr, "wall": wall,
                "cyc_compute": b.read(A(0, 0, CYC_COMPUTE)),
                "cyc_total": b.read(A(0, 0, CYC_TOTAL)),
                "cyc_maxtick": b.read(A(0, 0, CYC_MAXTICK))}

    @staticmethod
    def _signed(v):
        return v - (1 << 64) if v >> 63 else v
