CC ?= cc
CFLAGS ?= -O3 -march=native -Wall -Wextra -Wno-unused-parameter -pthread

all: runtime/stracheyrun

fpga-sim:
	$(MAKE) -s -C fpga
	$(MAKE) -s -C fpga uartsim

runtime/stracheyrun: runtime/stracheyrun.c
	$(CC) $(CFLAGS) -o $@ $<

test: runtime/stracheyrun fpga-sim
	python3 -m unittest discover -s tests -v

clean:
	rm -f runtime/stracheyrun examples/*.sg

.PHONY: all test clean fpga-sim
