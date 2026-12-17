CC ?= cc
CFLAGS ?= -O3 -march=native -Wall -Wextra -Wno-unused-parameter -pthread

all: runtime/weftrun

fpga-sim:
	$(MAKE) -s -C fpga
	$(MAKE) -s -C fpga uartsim

runtime/weftrun: runtime/weftrun.c
	$(CC) $(CFLAGS) -o $@ $<

test: runtime/weftrun fpga-sim
	python3 -m unittest discover -s tests -v

clean:
	rm -f runtime/weftrun examples/*.wg

.PHONY: all test clean fpga-sim
