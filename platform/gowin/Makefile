# Gowin platform layer (second vendor, M1: synthesis and simulation; place-and-route needs a
# board and the Gowin or Apicula toolchain).
#   make synth    Yosys synth_gowin of the board top: build/top.json, utilization in build/top_stat.txt
#   make netsim   Yosys synth_gowin of the engine alone -> gate netlist -> Verilator with Gowin
#                 cell models, driven by the same engine_sim harness: build/engine_netsim
ROOT   := $(abspath ../..)
RTL    := $(ROOT)/rtl
ENGINE := $(RTL)/engine/strachey_engine.v $(RTL)/engine/strachey_core.v $(RTL)/engine/strachey_codebank.v $(RTL)/engine/strachey_alu.v \
          $(RTL)/engine/strachey_div.v $(RTL)/engine/strachey_hash.v $(RTL)/engine/strachey_bgunit.v
SYSTEM := $(RTL)/strachey_engine_system.v $(RTL)/link/strachey_uart.v $(RTL)/link/strachey_uart_bridge.v \
          $(RTL)/link/strachey_bus_arb.v $(ENGINE)
CELLS  := $(shell yosys-config --datdir)/gowin/cells_sim.v
LIB    := $(ROOT)/cpp/build/libstrachey.a
SIZES  := -set NCORES 1 -set CA 9 -set RA 9 -set JA 9 -set SA 9 -set OA 8 -set HA 8 -set AA 6 -set TA 6 -set XA 6
BUILD  := build
$(shell mkdir -p build)

all: synth netsim

synth: $(BUILD)/top_stat.txt
$(BUILD)/top_stat.txt: strachey_gowin_top.v $(SYSTEM)
	yosys -q -l $(BUILD)/top.log -p "read_verilog -I$(RTL)/engine $(SYSTEM) strachey_gowin_top.v; \
	  synth_gowin -top strachey_gowin_top -json $(BUILD)/top.json; tee -o $@ stat"
	@grep -E "Number of cells|LUT|DFF|MULT|SP|DP|ALU" $@ | head -30

netsim: $(BUILD)/engine_netsim
$(BUILD)/engine_net.v: $(ENGINE)
	yosys -q -l $(BUILD)/engine.log -p "read_verilog -I$(RTL)/engine $(ENGINE); \
	  chparam $(SIZES) strachey_engine; synth_gowin -top strachey_engine; \
	  tee -o $(BUILD)/engine_stat.txt stat; write_verilog -noattr $@"
$(BUILD)/engine_netsim: $(BUILD)/engine_net.v bsram_sim.v $(ROOT)/platform/verilator/engine_sim.cpp $(LIB)
	rm -f $(BUILD)/obj_net/engine_netsim    # Verilator's make does not see $(LIB): force the link
	verilator -O2 --x-assign fast --x-initial fast -Wno-fatal -Wno-lint -Wno-style --no-timing \
	  -MAKEFLAGS "CFG_CXXFLAGS_STD_NEWEST=-std=c++20 OBJCACHE=" \
	  --cc --exe --build -j 4 --top-module strachey_engine --Mdir $(BUILD)/obj_net \
	  -CFLAGS "-std=c++20 -O2 -I$(ROOT)/cpp/include" -LDFLAGS "$(LIB) -pthread" -o engine_netsim \
	  bsram_sim.v $(BUILD)/engine_net.v $(CELLS) $(ROOT)/platform/verilator/engine_sim.cpp
	cp $(BUILD)/obj_net/engine_netsim $@

clean:
	rm -rf $(BUILD)

.PHONY: all synth netsim clean
