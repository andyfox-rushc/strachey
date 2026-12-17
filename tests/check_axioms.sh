#!/bin/bash
# Fail unless every listed theorem depends only on Lean's standard axioms.
set -euo pipefail
cd "$(dirname "$0")/../formal"
out=$("${LAKE:-$HOME/.elan/bin/lake}" env lean ../tests/Axioms.lean 2>&1 | grep -v 'module system' || true)
echo "$out"
n=$(grep -cE 'depends on axioms|does not depend on any axioms' <<<"$out" || true)
want=$(grep -c '^#print axioms' ../tests/Axioms.lean)
[ "$n" -eq "$want" ] || { echo "axiom check: expected $want results, got $n"; exit 1; }
if grep -qE 'sorryAx|ofReduceBool|trustCompiler|error' <<<"$out"; then
  echo "axiom check: FAILED (sorry, native_decide or an error)"; exit 1
fi
echo "axiom check: OK ($n theorems, standard axioms only)"
