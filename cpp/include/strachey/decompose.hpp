// decompose: parallel decomposition of a process by congruences (spec/strachey-core.md §5).
//
//   decompose u by {mod d_1, ..., mod d_k}
//
// The instance u of process P, whose state is in Mod[m], is replaced by k independent lane
// processes P_j, where P_j computes P's state image under q_j : Mod[m] -> Mod[d_j], plus the
// reconstruction r (CRT). The lanes are separate processes, hence run in parallel (Theorem 4),
// and the outputs are unchanged.
//
// Soundness (formal/Strachey): each q_j is a ring homomorphism (`Crt.reduce_isHom`), so its
// kernel is an SP partition and q_j commutes with every run (`Machine.IsHom.run`); the k
// kernels meet in the identity partition exactly when the d_j's residues determine the state
// (`Crt.q_separates` for 7, 11, 13), and then the run is recovered from the lanes
// (`Machine.decompose_by`). The transformation succeeds only on the homomorphic fragment
// where q_j can be pushed node by node; anything else is refused with a reason. (Table
// decompositions with a checked partition-pair certificate come in M5.)
#pragma once

#include <string>
#include <vector>

#include "strachey/sg.hpp"

namespace strachey {

struct DecomposeResult {
    sg::Design design;
    std::string certificate;   // human-readable record of what was proved where
};

// Requirements: every register of u's process has type Mod[m]; every node that depends on a
// register is of type Mod[m] and is const/madd/msub/mneg/mmul/wrap/mux (mux selects must not
// depend on the state); every output is a register; no asserts; the d_j are pairwise coprime
// with product m.
DecomposeResult decompose(const sg::Design& d, const std::string& inst, const std::vector<i64>& moduli);

}  // namespace strachey
