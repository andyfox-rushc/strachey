# Verilator platform layer: the engine at 1, 2 and 4 cores (direct bus), and the full system
# (UART, host link, engine and the monitor running the prompt firmware) on a pseudo-terminal.
#   make            build/engine_sim_1, _2, _4 and build/uart_sim
ROOT   := $(abspath ../..)
RTL    := $(ROOT)/rtl
ENGINE := $(RTL)/engine/strachey_engine.v $(RTL)/engine/strachey_core.v $(RTL)/engine/strachey_codebank.v $(RTL)/engine/strachey_alu.v \
          $(RTL)/engine/strachey_div.v $(RTL)/engine/strachey_hash.v $(RTL)/engine/strachey_bgunit.v
SYSTEM := $(RTL)/strachey_engine_system.v $(RTL)/link/strachey_uart.v $(RTL)/link/strachey_uart_bridge.v \
          $(RTL)/link/strachey_bus_arb.v $(RTL)/soc/strachey_monitor.v $(RTL)/third_party/picorv32/picorv32.v $(ENGINE)
FIRMWARE := $(ROOT)/firmware/build/firmware.hex
# Every translation unit, Verilator's runtime included, is compiled to one C++ standard
# (-MAKEFLAGS CFG_CXXFLAGS_STD_NEWEST=...): verilated.mk adds its own -std otherwise, and a model
# compiled under two standards can disagree with itself about its layout (a segfault in eval).
# the system simulation is the AC701's configuration (platform/ac701/strachey_ac701_top.v), so the
# prompt's transcripts, cycle counts included, are the board's
AC701  := -GNCORES=4 -GCA=11 -GRA=11 -GJA=11 -GSA=11 -GOA=10 -GHA=10 -GAA=8 -GTA=8 -GXA=8 -GCLK_HZ=80000000 -GRAM_WORDS=65536
LIB    := $(ROOT)/cpp/build/libstrachey.a
VFLAGS := -O3 --x-assign fast --x-initial fast -Wno-fatal -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC \
          -I$(RTL)/engine --cc --exe --build -j 4
CFLAGS := -std=c++20 -O2 -I$(ROOT)/cpp/include
BUILD  := build
$(shell mkdir -p build)

all: $(BUILD)/engine_sim_1 $(BUILD)/engine_sim_2 $(BUILD)/engine_sim_4 $(BUILD)/uart_sim $(BUILD)/div_test

$(LIB):
	$(MAKE) -C $(ROOT)/cpp

$(BUILD)/engine_sim_%: engine_sim.cpp $(ENGINE) $(LIB) $(RTL)/engine/strachey_engine_defs.vh
	rm -f $(BUILD)/obj_$*/engine_sim    # Verilator's make does not see $(LIB): force the link
	verilator $(VFLAGS) -GNCORES=$* --top-module strachey_engine --Mdir $(BUILD)/obj_$* \
	  -MAKEFLAGS "CFG_CXXFLAGS_STD_NEWEST=-std=c++20 OBJCACHE=" \
	  -CFLAGS "$(CFLAGS) -DENGINE_PROBE" -LDFLAGS "$(LIB) -pthread" -o engine_sim $(ENGINE) $(abspath engine_sim.cpp)
	cp $(BUILD)/obj_$*/engine_sim $@

$(FIRMWARE): FORCE
	$(MAKE) -C $(ROOT)/firmware

$(BUILD)/uart_sim: uart_sim.cpp $(SYSTEM) $(RTL)/engine/strachey_engine_defs.vh $(FIRMWARE)
	verilator $(VFLAGS) $(AC701) -GCLKS_PER_BIT=16 -GMONITOR=1 -GFIRMWARE='"$(FIRMWARE)"' \
	  -MAKEFLAGS "CFG_CXXFLAGS_STD_NEWEST=-std=c++17 OBJCACHE=" \
	  --top-module strachey_engine_system --Mdir $(BUILD)/obj_uart \
	  -CFLAGS "-O2 -std=c++17" -o uart_sim $(SYSTEM) $(abspath uart_sim.cpp)
	cp $(BUILD)/obj_uart/uart_sim $@

# the engine's divider alone, against 128-bit integer arithmetic (tests/m4)
$(BUILD)/div_test: div_test.cpp $(RTL)/engine/strachey_div.v
	verilator $(VFLAGS) --top-module strachey_div --Mdir $(BUILD)/obj_div \
	  -MAKEFLAGS "CFG_CXXFLAGS_STD_NEWEST=-std=c++20 OBJCACHE=" \
	  -CFLAGS "$(CFLAGS)" -o div_test $(RTL)/engine/strachey_div.v $(abspath div_test.cpp)
	cp $(BUILD)/obj_div/div_test $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean FORCE
