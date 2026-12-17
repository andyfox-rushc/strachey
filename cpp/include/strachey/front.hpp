// The Strachey front end: surface language (.strachey) -> core graph (sg::Design).
//
// A port of the prototype's parser and elaborator (strachey-0.1/strachey/syntax.py and
// elab.py), which remain the oracle: for every source the two produce byte-identical
// graph text (tests/m3/front.sh). The elaborator's order of node creation is kept
// exactly, because hash-consing and dead-node removal make the final numbering depend
// on it.
#pragma once

#include <string>

#include "strachey/sg.hpp"

namespace strachey::front {

// Elaborate `src`. `top` names the design (a proc or system); empty means the single
// system, or else the single process that no other process instantiates.
sg::Design elaborate(const std::string& src, const std::string& top = "");
sg::Design elaborate_file(const std::string& path, const std::string& top = "");

// The representation of every port, register and memory of the design (`T as R`, or the
// tools' choice for an abstract type), with its width in bits: `strachey repr`.
std::string representations(const std::string& src, const std::string& top = "");

}  // namespace strachey::front
