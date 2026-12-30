#ifndef BJVM_JIT_ORDER_H
#define BJVM_JIT_ORDER_H

#include "analysis.h"

// Both permutations have block_count entries. Subtree ends are exclusive
// positions in the output order, indexed by the original block number.
typedef struct {
  int *topo_to_block;
  int *block_to_topo;
  int *subtree_end;
} jit_order;

bool jit_order_build(const code_analysis *analysis, jit_order *out);
void jit_order_free(jit_order *order);

#endif
