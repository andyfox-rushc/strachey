SHELL := /bin/bash
# Strachey: top-level build and conformance checks.
#   make check      everything below except the slow vendor builds
#   make formal     Lean proofs, and a check that they use no axioms beyond Lean's standard three
#   make proto      the Strachey 0.1 prototype's test suite
#   make cpp        the C++ host (libstrachey, libstracheydev, the strachey tool)
#   make m1         M1 acceptance: host tools and decompose (tests/m1/run.sh), then one .sti on
#                   every executor: host, Lean oracle, engine RTL at 1/2/4 cores, UART path
#                   (tests/m1/executors.sh; also the Gowin netlist once `make gowin` has built it,
#                   and a board if STRACHEY_DEVICE=/dev/ttyUSB0 is set)
#   make m2         the FPGA prompt: firmware (riscv64-unknown-elf-gcc), then a scripted terminal
#                   transcript through the Verilator model of the AC701 system (tests/m2/run.sh;
#                   on a board too if STRACHEY_DEVICE is set); Z3 against the model checker
#                   (tests/m2/smt.sh)
#   make m6         the other boards' configurations (tests/m6/run.sh): the DE10-Nano's system runs
#                   M2's session and every image, the Tang Primer 20K's engine every image that
#                   fits it; on the boards too if STRACHEY_DE10 / STRACHEY_TANG name their ports
#   make gowin      second vendor: Yosys synth_gowin and the gate-level netlist simulation (slow)
#   make ac701      the AC701 bitstream (Vivado on Windows); then `make -C platform/ac701 program`

LAKE ?= $(HOME)/.elan/bin/lake

check: formal proto m1 m2 m3 m4 m5 m6 m7

formal:
	cd formal && $(LAKE) build 2>&1 | grep -E 'error|warning|Build completed'; test $${PIPESTATUS[0]} -eq 0
	LAKE=$(LAKE) tests/check_axioms.sh

proto:
	$(MAKE) -s -C strachey-0.1
	$(MAKE) -s -C strachey-0.1 test

cpp:
	$(MAKE) -s -C cpp

oracle:
	cd formal && $(LAKE) build strachey-oracle 2>&1 | grep -E 'error|warning'; test $${PIPESTATUS[0]} -eq 0

verilator: cpp
	$(MAKE) -s -C platform/verilator

m1: cpp oracle verilator
	tests/m1/run.sh
	tests/m1/executors.sh

m4: cpp verilator
	tests/m4/run.sh

m6: cpp verilator
	$(MAKE) -s -C platform/verilator boards
	tests/m6/run.sh

m7: cpp verilator oracle
	$(MAKE) -s -C platform/verilator build/engine_sim_ac701 build/engine_sim_ac701l
	tests/m7/run.sh

m5: cpp verilator oracle
	tests/m5/tables.sh
	tests/m5/tabulate.sh
	tests/m5/encode.sh

m3: cpp
	tests/m3/front.sh
	tests/m3/mem.sh
	tests/m3/bits.sh
	tests/m3/repr.sh
	tests/m3/mufp.sh

m2: cpp
	$(MAKE) -s -C firmware
	$(MAKE) -s -C platform/verilator build/uart_sim
	tests/m2/run.sh
	tests/m2/smt.sh

gowin: cpp
	$(MAKE) -s -C platform/gowin

ac701:
	$(MAKE) -C platform/ac701 bit

.PHONY: m3 m4 m5 m6 m7 check formal proto cpp oracle verilator m1 m2 gowin ac701
