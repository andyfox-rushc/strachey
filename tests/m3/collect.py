"""Collect every source the prototype's tests elaborate (the front-end oracle's corpus).

    python3 tests/m3/collect.py OUTDIR

Runs strachey-0.1's unit tests with strachey.elab.elaborate wrapped: each call's source and
top are written to OUTDIR/NNN.strachey (+ NNN.top), with the prototype's result: the graph
(NNN.sg) or its error message (NNN.err).
"""
import os
import sys
import unittest

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "strachey-0.1")
sys.path.insert(0, root)
out = sys.argv[1]
os.makedirs(out, exist_ok=True)

from strachey import elab, graph  # noqa: E402

real = elab.elaborate
seen = {}


def recording(src, top=None):
    key = (src, top)
    if key not in seen:
        n = seen[key] = len(seen)
        base = os.path.join(out, f"{n:03d}")
        open(base + ".strachey", "w").write(src)
        if top:
            open(base + ".top", "w").write(top)
        try:
            d = real(src, top)
        except Exception as e:   # noqa: BLE001: the oracle's verdict, whatever it is
            open(base + ".err", "w").write(str(e) + "\n")
            raise
        open(base + ".sg", "w").write(graph.write_design(d))
        return d
    return real(src, top)


elab.elaborate = recording
os.chdir(root)
suite = unittest.defaultTestLoader.discover("tests")
for mod in list(sys.modules.values()):   # modules that imported the name directly
    if getattr(mod, "elaborate", None) is real:
        mod.elaborate = recording
res = unittest.TextTestRunner(stream=open(os.devnull, "w")).run(suite)
print(f"{len(seen)} sources from {res.testsRun} tests ({'ok' if res.wasSuccessful() else 'FAILED'})")
sys.exit(0 if res.wasSuccessful() else 1)
