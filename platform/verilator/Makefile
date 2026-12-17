# Verilator platform layer: the engine at 1, 2 and 4 cores (direct bus), and the full system
# (UART bridge + engine) on a pseudo-terminal for the driver path.
#   make            build/engine_sim_1, _2, _4 and build/uart_sim
ROOT   := $(abspath ../..)
RTL    := $(ROOT)/rtl
ENGINE := $(RTL)/engine/strachey_engine.v $(RTL)/engine/strachey_core.v $(RTL)/engine/strachey_alu.v \
          $(RTL)/engine/strachey_div.v $(RTL)/engine/strachey_hash.v
SYSTEM := $(RTL)/strachey_engine_system.v $(RTL)/link/strachey_uart_bridge.v $(ENGINE)
LIB    := $(ROOT)/cpp/build/libstrachey.a
VFLAGS := -O3 --x-assign fast --x-initial fast -Wno-fatal -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC \
          -I$(RTL)/engine --cc --exe --build -j 4
CFLAGS := -std=c++20 -O2 -I$(ROOT)/cpp/include
BUILD  := build
$(shell mkdir -p build)

all: $(BUILD)/engine_sim_1 $(BUILD)/engine_sim_2 $(BUILD)/engine_sim_4 $(BUILD)/uart_sim

$(LIB):
	$(MAKE) -C $(ROOT)/cpp

$(BUILD)/engine_sim_%: engine_sim.cpp $(ENGINE) $(LIB) $(RTL)/engine/strachey_engine_defs.vh
	verilator $(VFLAGS) -GNCORES=$* --top-module strachey_engine --Mdir $(BUILD)/obj_$* \
	  -CFLAGS "$(CFLAGS)" -LDFLAGS "$(LIB) -pthread" -o engine_sim $(ENGINE) $(abspath engine_sim.cpp)
	cp $(BUILD)/obj_$*/engine_sim $@

$(BUILD)/uart_sim: uart_sim.cpp $(SYSTEM) $(RTL)/engine/strachey_engine_defs.vh
	verilator $(VFLAGS) -GNCORES=2 -GCLKS_PER_BIT=16 --top-module strachey_engine_system --Mdir $(BUILD)/obj_uart \
	  -CFLAGS "-O2" -o uart_sim $(SYSTEM) $(abspath uart_sim.cpp)
	cp $(BUILD)/obj_uart/uart_sim $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
