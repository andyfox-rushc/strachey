# PicoRV32 (third party)

`picorv32.v` and `COPYING` are unmodified copies from https://github.com/YosysHQ/picorv32,
commit `ef203c2b0a3fb793280f5114941416c425c5b461`. PicoRV32 is by Claire Xenia Wolf and is
distributed under the ISC licence in `COPYING` (also at the top of `picorv32.v`).

Strachey uses it as the monitor processor that runs the FPGA-resident prompt
(`rtl/soc/strachey_soc.v`, firmware in `firmware/`). Only the `picorv32` module (native
memory interface) is instantiated.
