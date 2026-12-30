#include "jit_order.h"
#include <stdlib.h>

void jit_order_free(jit_order *order) {
  free(order->topo_to_block);
  free(order->block_to_topo);
  free(order->subtree_end);
  *order = (jit_order){};
}

// Visit each immediate dominator before its children, with siblings in
// reverse CFG postorder. This keeps loop bodies contiguous without sorting
// each child list or recursing on Java control flow. DFS postorder numbers
// are dense, so a single bucket pass builds the sibling links.
bool jit_order_build(const code_analysis *analysis, jit_order *out) {
  const int count = analysis->block_count;
  const basic_block *blocks = analysis->blocks;
  *out = (jit_order){};
  if (!blocks || count <= 0)
    return false;

  typedef struct {
    int by_post, child, sibling;
  } links;
  links *work = calloc(count, sizeof(links));
  out->topo_to_block = calloc(count, sizeof(int));
  out->block_to_topo = calloc(count, sizeof(int));
  out->subtree_end = calloc(count, sizeof(int));
  if (!work || !out->topo_to_block || !out->block_to_topo || !out->subtree_end)
    goto invalid;

  // Zero is the root, never a child. It serves as the end of each list.
  if (blocks[0].dfs_post != (u32)(count - 1))
    goto invalid;
  for (int i = 1; i < count; ++i) {
    u32 post = blocks[i].dfs_post;
    if (post >= (u32)(count - 1) || work[post].by_post || blocks[i].idom >= (u32)count)
      goto invalid;
    work[post].by_post = i;
  }
  for (int post = 0; post < count - 1; ++post) {
    int child = work[post].by_post;
    links *parent = &work[blocks[child].idom];
    work[child].sibling = parent->child;
    parent->child = child;
  }

  int current = 0;
  int size = 0;
  for (;;) {
    out->block_to_topo[current] = size;
    out->topo_to_block[size++] = current;
    if (work[current].child) {
      current = work[current].child;
      continue;
    }
    // Close all finished subtrees before visiting the next sibling.
    while (true) {
      out->subtree_end[current] = size;
      if (!current || work[current].sibling)
        break;
      current = blocks[current].idom;
    }
    if (!current)
      break;
    current = work[current].sibling;
  }
  if (size != count)
    goto invalid;
  free(work);
  return true;

invalid:
  free(work);
  jit_order_free(out);
  return false;
}
