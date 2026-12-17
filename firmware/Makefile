# strachey-mon, the firmware of the FPGA-resident prompt (runs on the PicoRV32 monitor,
# rtl/soc/strachey_monitor.v). Output: build/firmware.hex for $readmemh, 64 KiW (256 KiB).
#   make            build/firmware.hex (and build/firmware.elf, build/firmware.lst)
ROOT  := $(abspath ..)
CC    := /usr/bin/riscv64-unknown-elf-gcc
OBJCOPY := /usr/bin/riscv64-unknown-elf-objcopy
OBJDUMP := /usr/bin/riscv64-unknown-elf-objdump
CFLAGS := -march=rv32im -mabi=ilp32 -Os -ffreestanding -fno-builtin -nostdlib -Wall -Wextra \
          -Wno-unused-parameter -ffunction-sections -fdata-sections -std=c11
LDFLAGS := -march=rv32im -mabi=ilp32 -nostdlib -T link.ld -Wl,--gc-sections -Wl,-Map,build/firmware.map
SRC   := start.S lib.c sti.c engine.c regex.c hs.c sym.c prompt.c build/demos.c
B     := $(ROOT)/cpp/build/strachey
PROTO := $(ROOT)/strachey-0.1
PY    := cd $(PROTO) && python3 -m strachey
D     := build/demos
$(shell mkdir -p build/demos)

DEMOS := counter traffic fir mac mac_rns ring nar mod6 machines
DEMO_STI := $(DEMOS:%=$(D)/%.sti)

all: build/firmware.hex

build/firmware.elf: $(SRC) hw.h lib.h sti.h engine.h regex.h hs.h sym.h link.ld
	$(CC) $(CFLAGS) $(LDFLAGS) -I. -o $@ $(SRC) -lgcc
	$(OBJDUMP) -d $@ > build/firmware.lst
	@/usr/bin/riscv64-unknown-elf-size $@

build/firmware.bin: build/firmware.elf
	$(OBJCOPY) -O binary $< $@

# one 32-bit little-endian word per line, padded to the RAM size
build/firmware.hex: build/firmware.bin
	python3 -c "import sys; b=open(sys.argv[1],'rb').read(); n=256*1024; assert len(b)<=n, 'firmware too big'; b=b+bytes(n-len(b)); open(sys.argv[2],'w').write(''.join('%08x\n'%int.from_bytes(b[i:i+4],'little') for i in range(0,n,4)))" $< $@

build/demos.c: gen_demos.py $(DEMO_STI)
	python3 gen_demos.py $@ \
	  "counter=$(D)/counter.sti=4-digit decimal counter, a process per digit" \
	  "traffic=$(D)/traffic.sti=junction controller: enum phases, two safety asserts" \
	  "fir=$(D)/fir.sti=4-tap FIR filter" \
	  "mac=$(D)/mac.sti=multiply-accumulate in Mod[1001]" \
	  "mac_rns=$(D)/mac_rns.sti=mac decomposed by CRT into Mod 7, 11, 13 lanes" \
	  "ring=$(D)/ring.sti=ring of 12 cells, each reading its neighbours" \
	  "nar=$(D)/nar.sti=an accumulator whose narrow obligation fails at tick 5" \
	  "mod6=$(D)/mod6.sti=a counter mod 6: Hartmanis-Stearns split it into mod 2 and mod 3" \
	  "machines=$(D)/machines.sti=a lift door and a mod 6 counter entered as machines (states, a table)"

$(D)/%.sg: $(PROTO)/examples/%.strachey
	$(PY) compile $< -o $(abspath $@) > /dev/null
$(D)/machines.sg: $(ROOT)/examples/machines.strachey
	$(PY) compile $< -o $(abspath $@) > /dev/null
$(D)/mac.sg: $(ROOT)/examples/mac.strachey
	$(PY) compile $< -o $(abspath $@) > /dev/null
$(D)/mac_rns.sg: $(D)/mac.sg
	$(B) decompose $< --inst u --by 7,11,13 -o $@ > /dev/null
$(D)/ring.strachey:
	python3 $(PROTO)/examples/gen_ring.py 12 3 > $@
$(D)/ring.sg: $(D)/ring.strachey
	$(PY) compile $(abspath $<) -o $(abspath $@) > /dev/null
$(D)/mod6.sg: mod6.strachey
	$(PY) compile $(abspath $<) -o $(abspath $@) > /dev/null
$(D)/nar.sg: nar.strachey
	$(PY) compile $(abspath $<) -o $(abspath $@) > /dev/null
$(D)/%.sti: $(D)/%.sg
	$(B) compile $< -o $@ > /dev/null

clean:
	rm -rf build

.PHONY: all clean
.SECONDARY:
