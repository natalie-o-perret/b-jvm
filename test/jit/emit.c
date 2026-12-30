// White-box driver. Compile the backend once, without exporting private
// helpers in the VM ABI. Unused VM entry points are discarded at link time.
#include "dumb_jit.c"
#include <assert.h>

static void check_order(void) {
  basic_block blocks[] = {{.dfs_post = 3}, {.dfs_post = 1}, {.dfs_post = 2}, {.dfs_post = 0}};
  code_analysis cfg = {.blocks = blocks, .block_count = 4};
  jit_order order;
  assert(jit_order_build(&cfg, &order));
  int expected[] = {0, 2, 1, 3};
  for (int i = 0; i < 4; ++i) {
    assert(order.topo_to_block[i] == expected[i]);
    assert(order.block_to_topo[expected[i]] == i);
    assert(order.subtree_end[expected[i]] == (i ? i + 1 : 4));
  }
  jit_order_free(&order);

  // The nested loop must close before the final sibling.
  blocks[2].is_loop_header = true;
  blocks[1].idom = 2;
  arrput(blocks[2].prev, 0);
  arrput(blocks[2].prev, 1);
  arrput(blocks[3].prev, 1);
  arrput(blocks[3].prev, 2);
  method_jit_ctx *context = make_topo(&cfg);
  assert(context && context->order.subtree_end[2] == 3);
  assert(arrlen(context->creations[0].requested) == 2);
  assert(arrlen(context->creations[1].requested) == 1);
  assert(context->creations[1].requested[0] == 3 << 1);
  free_topo_ctx(context);
  arrfree(blocks[2].prev);
  arrfree(blocks[3].prev);

  blocks[2].idom = 1;
  assert(!jit_order_build(&cfg, &order)); // cycle
  blocks[2].idom = 4;
  assert(!jit_order_build(&cfg, &order)); // invalid parent
  blocks[2].idom = 0;
  blocks[2].dfs_post = 1;
  assert(!jit_order_build(&cfg, &order)); // duplicate postorder
  cfg.block_count = 0;
  assert(!jit_order_build(&cfg, &order));

  int n = 65535;
  cfg.blocks = calloc(n, sizeof(basic_block));
  cfg.block_count = n;
  for (int i = 0; i < n; ++i) {
    cfg.blocks[i].dfs_post = n - i - 1;
    cfg.blocks[i].idom = i ? i - 1 : 0;
  }
  assert(jit_order_build(&cfg, &order));
  for (int i = 0; i < n; ++i)
    assert(order.topo_to_block[i] == i && order.subtree_end[i] == n);
  jit_order_free(&order);
  free(cfg.blocks);
}

static void export_expr(wasm_module *m, const char *name, wasm_type in, wasm_type out, expression e) {
  wasm_export_function(m, wasm_add_function(m, in, out, wasm_void(), e, name));
}

// Feed analysed instructions through the same basic-block compiler as the
// VM. These small fixtures each have two parameters of the same type.
static void lower_binary(wasm_module *m, const char *name, type_kind kind, bytecode_insn *insns, u16 *depths,
                         int count) {
  int locals[8], stack[24];
  memset(locals, -1, sizeof(locals));
  memset(stack, -1, sizeof(stack));
  method_jit_ctx context = {.module = m, .stack_to_local = stack, .local_to_local = locals};
  ctx = &context;
  wasm_value_type *params = nullptr;
  for (int i = 0; i < 2; ++i) {
    arrput(params, to_wasm_type(kind));
    locals[slot_index(i, to_wasm_type(kind))] = i;
  }
  init_function_builder(m, &ctx->fb, params, wasm_int32());
  arrfree(params);

  stack_summary **states = calloc(count, sizeof(*states));
  for (int i = 0; i < count; ++i) {
    states[i] = calloc(1, sizeof(stack_summary) + (depths[i] + 2) * sizeof(type_kind));
    states[i]->locals = 2;
    states[i]->stack = depths[i];
    for (int j = 0; j < depths[i] + 2; ++j)
      states[i]->entries[j] = kind;
    if (insns[i].kind == insn_ireturn)
      states[i]->entries[0] = TYPE_KIND_INT;
  }
  code_analysis analysis = {.stack_states = states, .insn_index_to_sd = depths};
  ctx->analysis = &analysis;
  basic_block bb = {.start = insns, .insn_count = count};
  expression lowered = compile_bb(&bb);
  if (name) {
    assert(lowered && !ctx->requires_interpreter && ctx->curr_pc == count - 1);
    expression steps[] = {lowered, wasm_unreachable(m)};
    expression body = wasm_block(m, steps, 2, wasm_int32(), false);
    wasm_export_function(m, finalize_function_builder(&ctx->fb, name, body));
  } else {
    assert(!lowered && ctx->requires_interpreter && !ctx->building);
    arrfree(ctx->fb.params);
    arrfree(ctx->fb.locals);
  }
  for (int i = 0; i < count; ++i)
    free(states[i]);
  free(states);
  ctx = nullptr;
}

static void check_lowering(wasm_module *m) {
  bytecode_insn add[] = {{.kind = insn_iload}, {.kind = insn_iload, .index = 1}, {.kind = insn_iadd},
                         {.kind = insn_istore}, {.kind = insn_iload}, {.kind = insn_ireturn}};
  lower_binary(m, "add", TYPE_KIND_INT, add, (u16[]){0, 1, 2, 1, 0, 1}, 6);
  bytecode_insn cmp[] = {{.kind = insn_dload}, {.kind = insn_dload, .index = 1}, {.kind = insn_dcmpg},
                         {.kind = insn_ireturn}};
  lower_binary(m, "cmpg", TYPE_KIND_DOUBLE, cmp, (u16[]){0, 1, 2, 1}, 4);
  cmp[2].kind = insn_dcmpl;
  lower_binary(m, "cmpl", TYPE_KIND_DOUBLE, cmp, (u16[]){0, 1, 2, 1}, 4);

  // [a b] -> [b a b] -> [b a] -> [a b] -> [a b a b] -> [a b a b a b]
  // -> [a b a b] -> [a b] -> [a - b].
  bytecode_insn moves[] = {{.kind = insn_iload}, {.kind = insn_iload, .index = 1}, {.kind = insn_dup_x1},
                           {.kind = insn_pop}, {.kind = insn_swap}, {.kind = insn_dup2}, {.kind = insn_dup2_x2},
                           {.kind = insn_pop2}, {.kind = insn_pop2}, {.kind = insn_isub}, {.kind = insn_ireturn}};
  lower_binary(m, "moves", TYPE_KIND_INT, moves, (u16[]){0, 1, 2, 3, 2, 2, 4, 6, 4, 2, 1}, 11);

  bytecode_insn boolean[] = {{.kind = insn_iload}, {.kind = insn_putstatic_Z, .ic = (void *)16},
                             {.kind = insn_getstatic_Z, .ic = (void *)16}, {.kind = insn_ireturn}};
  lower_binary(m, "booleanField", TYPE_KIND_INT, boolean, (u16[]){0, 1, 0, 1}, 4);

  // A partial block that requires a side exit must never be published.
  method_descriptor descriptor = {.return_type = {.repr_kind = TYPE_KIND_VOID}};
  cp_method target = {.descriptor = &descriptor, .access_flags = ACCESS_STATIC};
  bytecode_insn invoke = {.kind = insn_invokestatic_resolved, .ic = &target};
  lower_binary(m, nullptr, TYPE_KIND_INT, &invoke, (u16[]){0}, 1);
  bytecode_insn throwing[] = {{.kind = insn_aload}, {.kind = insn_athrow}};
  lower_binary(m, nullptr, TYPE_KIND_REFERENCE, throwing, (u16[]){0, 1}, 2);
  bytecode_insn unsupported[] = {{.kind = insn_iload}, {.kind = insn_monitorenter}};
  lower_binary(m, nullptr, TYPE_KIND_INT, unsupported, (u16[]){0, 1}, 2);
  bytecode_insn npe[] = {{.kind = insn_aload}, {.kind = insn_arraylength}};
  lower_binary(m, nullptr, TYPE_KIND_REFERENCE, npe, (u16[]){0, 1}, 2);
  bytecode_insn spill[] = {{.kind = insn_iload}, {.kind = insn_iload, .index = 1}, {.kind = insn_idiv}};
  lower_binary(m, nullptr, TYPE_KIND_INT, spill, (u16[]){0, 1, 2}, 3);
}

// A complete analysed static int sign(int x) with two forward labels.
// The generated entry also accepts the thread and method ABI parameters.
static void check_method(wasm_module *m) {
  bytecode_insn code[] = {{.kind = insn_iload}, {.kind = insn_iflt, .index = 4},
                          {.kind = insn_iconst, .integer_imm = 1}, {.kind = insn_ireturn},
                          {.kind = insn_iconst, .integer_imm = -1}, {.kind = insn_ireturn}};
  basic_block blocks[] = {{.start = code, .insn_count = 2, .dfs_post = 2},
                          {.start = code + 2, .start_index = 2, .insn_count = 2, .dfs_post = 1},
                          {.start = code + 4, .start_index = 4, .insn_count = 2, .dfs_post = 0}};
  arrput(blocks[1].prev, 0);
  arrput(blocks[2].prev, 0);
  stack_summary *states[6];
  u16 depths[6] = {0, 1, 0, 1, 0, 1};
  for (int i = 0; i < 6; ++i) {
    states[i] = calloc(1, sizeof(stack_summary) + 2 * sizeof(type_kind));
    states[i]->locals = 1;
    states[i]->stack = depths[i];
    states[i]->entries[0] = states[i]->entries[1] = TYPE_KIND_INT;
  }
  code_analysis cfg = {.blocks = blocks, .block_count = 3, .stack_states = states, .insn_index_to_sd = depths};
  attribute_code attr = {.max_locals = 1, .max_stack = 1, .insn_count = 6};
  field_descriptor integer = {.repr_kind = TYPE_KIND_INT};
  method_descriptor desc = {.args = &integer, .args_count = 1, .return_type = integer};
  cp_method method = {.descriptor = &desc, .code = &attr, .code_analysis = &cfg, .access_flags = ACCESS_STATIC};
  assert(build_method(m, &method) && !ctx);
  int functions = arrlen(m->functions);
  code[5].kind = insn_monitorenter;
  assert(!build_method(m, &method) && !ctx && arrlen(m->functions) == functions);
  for (int i = 0; i < 6; ++i)
    free(states[i]);
  arrfree(blocks[1].prev);
  arrfree(blocks[2].prev);
}

int main(void) {
  check_order();
  wasm_module *m = wasm_module_create();
  wasm_type i = wasm_int32(), v = wasm_void();
  expression choose = wasm_if_else(m, wasm_local_get(m, 0, i), wasm_i32_const(m, 129), wasm_i32_const(m, -65), i);
  export_expr(m, "choose", i, i, choose);
  expression pair[] = {wasm_f64_const(m, 3.25), wasm_i64_const(m, INT64_MIN)};
  wasm_type tuple = wasm_make_tuple(m, (wasm_value_type[]){WASM_TYPE_KIND_FLOAT64, WASM_TYPE_KIND_INT64}, 2);
  export_expr(m, "pair", v, tuple, wasm_block(m, pair, 2, tuple, false));

  method_jit_ctx context = {.module = m};
  ctx = &context;
  expression args[] = {wasm_f64_const(m, -5.75), wasm_f64_const(m, 2)};
  export_expr(m, "remainder", v, wasm_float64(), upcall(wasm_runtime_drem, "ddd", args));
  ctx = nullptr;

  expression outer = wasm_block(m, nullptr, 0, v, false);
  expression jump = wasm_br(m, nullptr, outer);
  expression steps[] = {wasm_block(m, &jump, 1, v, false), wasm_unreachable(m)};
  wasm_update_block(m, outer, steps, 2, v, false);
  expression result[] = {outer, wasm_i32_const(m, 23)};
  export_expr(m, "skip", v, i, wasm_block(m, result, 2, i, false));
  export_expr(m, "empty", v, v, wasm_block(m, nullptr, 0, v, false));
  check_lowering(m);
  check_method(m);

  bytevector bytes = wasm_module_serialize(m);
  assert(fwrite(bytes.bytes, 1, arrlen(bytes.bytes), stdout) == (size_t)arrlen(bytes.bytes));
  arrfree(bytes.bytes);
  wasm_module_free(m);
}
