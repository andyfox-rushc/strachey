# libstrachey and the strachey host tool. (Plain make: no CMake needed for M1.)
CXX      ?= g++
CXXFLAGS ?= -std=c++20 -O2 -g -Wall -Wextra -Wpedantic -Wno-pedantic
CPPFLAGS += -Iinclude
LDLIBS   += -pthread
BUILD    := build

LIB_SRC  := $(wildcard src/*.cpp)
LIB_OBJ  := $(LIB_SRC:src/%.cpp=$(BUILD)/%.o)

all: $(BUILD)/strachey

$(BUILD)/libstrachey.a: $(LIB_OBJ)
	ar rcs $@ $^

$(BUILD)/%.o: src/%.cpp $(wildcard include/strachey/*.hpp) | $(BUILD)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

TOOLS := tools/strachey.cpp tools/repl.cpp tools/term.cpp
$(BUILD)/strachey: $(TOOLS) $(BUILD)/libstrachey.a
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(TOOLS) $(BUILD)/libstrachey.a -o $@ $(LDLIBS)

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
