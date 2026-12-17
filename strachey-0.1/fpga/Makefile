# Strachey FPGA overlay: simulation builds (Verilator) and the AC701 board build (Vivado).
#
#   make [NPE=8]      build/npe8_w64_aw10_iw10/strachey_fpga: overlay RTL + host driver on the bus
#   make uartsim      build/uartsim/strachey_uart_sim: overlay + UART bridge, serial port on a pty
#   make ac701        Vivado build of the AC701 bitstream -> out/strachey_ac701.bit (+ reports)
#   make program      program the AC701 over USB-JTAG with out/strachey_ac701.bit

NPE    ?= 8
W      ?= 64
AW     ?= 10
IW     ?= 10
CORE   := rtl/strachey_overlay.v rtl/strachey_pe.v rtl/strachey_hash.v
WARN   := -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-UNUSEDSIGNAL
VFLAGS := -O3 -Irtl $(WARN) -GNPE=$(NPE) -GW=$(W) -GAW=$(AW) -GIW=$(IW)

BUILD  := build/npe$(NPE)_w$(W)_aw$(AW)_iw$(IW)

$(BUILD)/strachey_fpga: $(CORE) rtl/strachey_defs.vh sim/strachey_fpga.cpp
	mkdir -p $(BUILD)
	verilator --cc --exe --build -j 0 $(VFLAGS) --top-module strachey_overlay --Mdir $(BUILD) \
	    -o strachey_fpga $(CORE) $(CURDIR)/sim/strachey_fpga.cpp >/dev/null

# UART-level simulation: the RTL's serial pins are bridged to a pseudo-terminal so
# the real host driver (python3 -m strachey fpga --port /dev/pts/N) can talk to it.
UCLKS  ?= 16
build/uartsim/strachey_uart_sim: $(CORE) rtl/strachey_uart_bridge.v rtl/strachey_system.v sim/strachey_uart_sim.cpp
	mkdir -p build/uartsim
	verilator --cc --exe --build -j 0 $(VFLAGS) -GCLKS_PER_BIT=$(UCLKS) --top-module strachey_system \
	    --Mdir build/uartsim -o strachey_uart_sim $(CORE) rtl/strachey_uart_bridge.v rtl/strachey_system.v \
	    $(CURDIR)/sim/strachey_uart_sim.cpp >/dev/null
uartsim: build/uartsim/strachey_uart_sim

# ---- AMD AC701.  Vivado runs on Windows and works in place on the WSL tree
# through a drive letter mapped to it (WSLDRIVE, default W: = \\wsl.localhost\<distro>).
# Its working and TEMP folders are vbuild/ here, so nothing is written to C:.
BOARD_NPE ?= 16
CLK_MHZ   ?= 80        # MMCM VCO 1000 MHz / CLK_MHZ must be a multiple of 0.125: 50, 80, 100, 125
BAUD      ?= 115200
VIVADO    ?= C:\AMDDesignTools\2025.2\Vivado\bin\vivado.bat
WSLDRIVE  ?= W:
WIN       = $(WSLDRIVE)$(subst /,\,$(1))
VWIN      := $(call WIN,$(CURDIR)/vbuild)
VRUN      = mkdir -p vbuild/tmp out && cd /mnt/c && cmd.exe /c "cd /d $(VWIN) && set TEMP=$(VWIN)\tmp&& set TMP=$(VWIN)\tmp&& $(VIVADO) -mode batch -nojournal -log vivado.log -source $(call WIN,$(CURDIR)/vivado/$(1)) $(2)"

ac701:
	$(call VRUN,build_ac701.tcl,-tclargs $(BOARD_NPE) $(CLK_MHZ) $(BAUD)) | tr -d '\r' | grep -E "STRACHEY_|ERROR|CRITICAL" ; true
	cp vbuild/vivado.log out/
	@grep STRACHEY_RESULT out/vivado.log || (echo "build failed: see out/vivado.log" && false)

program:
	$(call VRUN,program_ac701.tcl) | tr -d '\r' | grep -E "STRACHEY_|ERROR"

clean:
	rm -rf build vbuild

.PHONY: uartsim ac701 program clean
