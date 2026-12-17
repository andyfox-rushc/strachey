SHELL := /bin/bash
# Strachey: top-level build and conformance checks.
#   make check   everything below
#   make formal  Lean proofs, and a check that they use no axioms beyond Lean's standard three
#   make proto   the Strachey 0.1 prototype's test suite

LAKE ?= $(HOME)/.elan/bin/lake

check: formal proto

formal:
	cd formal && $(LAKE) build 2>&1 | grep -E 'error|warning|Build completed'; test $${PIPESTATUS[0]} -eq 0
	LAKE=$(LAKE) tests/check_axioms.sh

proto:
	$(MAKE) -s -C strachey-0.1
	$(MAKE) -s -C strachey-0.1 test

.PHONY: check formal proto
