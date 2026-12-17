# DE10-Nano platform layer (Cyclone V, 5CSEBA6U23I7), open-source flow:
#   make synth   Yosys synth_intel_alm -> build/top.json, cells in build/stat.txt
#   make pnr     nextpnr-mistral: placement, routing and timing -> build/pnr.log
#   make rbf     the bitstream, build/strachey_de10nano.rbf
#   make program load it into the FPGA over the board's USB-Blaster II (openFPGALoader)
# nextpnr-mistral places no DSP blocks yet, so multipliers are built from logic (-nodsp).
# Tools: OSS CAD Suite (yosys, openFPGALoader) and nextpnr-mistral (README: M6).
ROOT     := $(abspath ../..)
RTL      := $(ROOT)/rtl
SOURCES  := $(RTL)/strachey_engine_system.v $(wildcard $(RTL)/link/*.v) $(wildcard $(RTL)/engine/strachey_*.v) \
            $(wildcard $(RTL)/soc/*.v) $(RTL)/third_party/picorv32/picorv32.v strachey_de10nano_top.v
FIRMWARE := $(ROOT)/firmware/build/firmware.hex
TOOLS    ?= $(HOME)/tools
YOSYS    ?= $(TOOLS)/oss-cad-suite/bin/yosys
NEXTPNR  ?= $(TOOLS)/nextpnr-mistral/bin/nextpnr-mistral
LOADER   ?= $(TOOLS)/oss-cad-suite/bin/openFPGALoader
NCORES   ?= 1
SIZES    ?= -set CA 11
FREQ     ?= 50
BUILD    := build
$(shell mkdir -p $(BUILD))

all: rbf

synth: $(BUILD)/top.json
$(BUILD)/top.json: $(SOURCES) $(FIRMWARE) Makefile
	cp $(FIRMWARE) $(BUILD)/firmware.hex
	cd $(BUILD) && $(YOSYS) -q -l synth.log -p "read_verilog -I$(RTL)/engine $(abspath $(SOURCES)); \
	  chparam -set NCORES $(NCORES) $(SIZES) strachey_de10nano_top; \
	  synth_intel_alm -family cyclonev -nodsp -top strachey_de10nano_top; write_json top.json; tee -q -o stat.txt stat"

pnr: $(BUILD)/routed.json
$(BUILD)/routed.json: $(BUILD)/top.json de10nano.qsf
	$(NEXTPNR) --device 5CSEBA6U23I7 --json $< --qsf de10nano.qsf --freq $(FREQ) --write $@ -l $(BUILD)/pnr.log

rbf: $(BUILD)/strachey_de10nano.rbf
$(BUILD)/strachey_de10nano.rbf: $(BUILD)/top.json de10nano.qsf
	$(NEXTPNR) --device 5CSEBA6U23I7 --json $< --qsf de10nano.qsf --freq $(FREQ) --rbf $@ -l $(BUILD)/pnr.log

program: $(BUILD)/strachey_de10nano.rbf
	$(LOADER) -b de10nano $<

clean:
	rm -rf $(BUILD)

.PHONY: all synth pnr rbf program clean
