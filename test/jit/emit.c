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
  blocks[2].prev[0] = 4;
  assert(!make_topo(&cfg)); // invalid predecessor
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
  // Reject invalid frame sizes before assigning parameter locals.
  attr.max_locals = 0;
  assert(!build_method(m, &method) && !ctx);
  attr.max_locals = 1;
  assert(build_method(m, &method) && !ctx);
  int functions = arrlen(m->functions);
  code[5].kind = insn_monitorenter;
  assert(!build_method(m, &method) && !ctx && arrlen(m->functions) == functions);
  for (int i = 0; i < 6; ++i)
    free(states[i]);
  arrfree(blocks[1].prev);
  arrfree(blocks[2].prev);
}

// Feed a single instruction its incoming stack summary. This is a lowering
// test, not a class-file verifier fixture. In particular a resolved site
// already has an inline cache, which javac cannot encode in a class file.
// Check each candidate twice. A frameless entry has to reject the whole
// method. A VM entry can leave a single opcode to its caller at runtime.
static int fallback_count;

static void reject_instruction(wasm_module *m, bytecode_insn insn, const char *incoming) {
  u16 depth = strlen(incoming);
  stack_summary *state = calloc(1, sizeof(*state) + depth * sizeof(type_kind));
  state->stack = depth;
  for (int i = 0; i < depth; ++i) {
    switch (incoming[i]) {
    case 'r': state->entries[i] = TYPE_KIND_REFERENCE; break;
    case 'i': state->entries[i] = TYPE_KIND_INT; break;
    case 'j': state->entries[i] = TYPE_KIND_LONG; break;
    case 'd': state->entries[i] = TYPE_KIND_DOUBLE; break;
    case 'f': state->entries[i] = TYPE_KIND_FLOAT; break;
    default: assert(false);
    }
  }
  basic_block bb = {.start = &insn, .insn_count = 1};
  code_analysis cfg = {.blocks = &bb, .block_count = 1, .stack_states = &state, .insn_index_to_sd = &depth};
  attribute_code code = {.max_stack = depth + 1, .insn_count = 1};
  method_descriptor desc = {.return_type = {.repr_kind = TYPE_KIND_VOID}};
  cp_method method = {.descriptor = &desc, .code = &code, .code_analysis = &cfg, .access_flags = ACCESS_STATIC};
  wasm_module *module = wasm_module_create();
  assert(!build_method(module, &method));
  assert(!ctx && !method.jit_entry && !arrlen(module->functions));
  wasm_module_free(module);
  wasm_function *fn = build_frame_method(m, &method);
  if (insn.kind == MAX_INSN_KIND) {
    assert(!fn); // not a real opcode
  } else {
    assert(fn && fn->exported && !ctx);
    // Node supplies a null array/receiver, a zero divisor or a failing
    // upcall. If a guard is missing the function falls through to a trap.
    bool pending = insn.kind == insn_new_resolved || insn.kind == insn_checkcast_resolved ||
                   insn.kind == insn_anewarray_resolved || insn.kind == insn_newarray;
    char *name = arena_alloc(&m->arena, 1, 64);
    snprintf(name, 64, "%s_%d_%s", pending ? "exception" : "resume", fallback_count, insn_code_to_string(insn.kind));
    fn->name = name;
  }
  free(state);
  ++fallback_count;
}

static void check_fallbacks(wasm_module *m) {
  const struct {
    insn_code_kind kind;
    const char *stack;
  } cases[] = {
      {insn_athrow, "r"}, {insn_monitorenter, "r"}, {insn_monitorexit, "r"},
      {insn_anewarray, "i"}, {insn_checkcast, "r"}, {insn_getfield, "r"},
      {insn_getstatic, ""}, {insn_instanceof, "r"}, {insn_invokedynamic, ""},
      {insn_new, ""}, {insn_putfield, "ri"}, {insn_putstatic, "i"},
      {insn_invokevirtual, "r"}, {insn_invokespecial, "r"}, {insn_invokestatic, ""},
      {insn_invokeinterface, "r"}, {insn_invokesigpoly, "r"}, {insn_jsr, ""}, {insn_ret, ""},
      {insn_multianewarray, "ii"}, {insn_tableswitch, "i"}, {insn_lookupswitch, "i"},
      {insn_arraylength, "r"}, {insn_aaload, "ri"}, {insn_aastore, "rir"},
      {insn_baload, "ri"}, {insn_bastore, "rii"}, {insn_caload, "ri"}, {insn_castore, "rii"},
      {insn_daload, "ri"}, {insn_dastore, "rid"}, {insn_faload, "ri"}, {insn_fastore, "rif"},
      {insn_iaload, "ri"}, {insn_iastore, "rii"}, {insn_laload, "ri"}, {insn_lastore, "rij"},
      {insn_saload, "ri"}, {insn_sastore, "rii"}, {insn_idiv, "ii"}, {insn_irem, "ii"},
      {insn_ldiv, "jj"}, {insn_lrem, "jj"}, {insn_getfield_I, "r"}, {insn_putfield_J, "rj"},
      {insn_getfield_L, "r"}, {insn_putfield_L, "rr"},
  };
  // An unrecognised opcode takes the direct negative-status exit.
  reject_instruction(m, (bytecode_insn){.kind = MAX_INSN_KIND}, "");
  for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i)
    reject_instruction(m, (bytecode_insn){.kind = cases[i].kind}, cases[i].stack);

  cp_entry constant = {.kind = CP_KIND_STRING};
  bytecode_insn ldc = {.kind = insn_ldc, .cp = &constant};
  reject_instruction(m, ldc, "");
  constant.kind = CP_KIND_CLASS;
  // An unsuccessful lookup caches a linkage error in the mirror slot.
  // A non-null vm_object alone cannot be loaded as a Class.
  constant.class_info.vm_object = &constant;
  reject_instruction(m, ldc, "");
  constant.kind = CP_KIND_DYNAMIC_CONSTANT;
  reject_instruction(m, ldc, "");

  classdesc owner = {};
  reject_instruction(m, (bytecode_insn){.kind = insn_new_resolved, .classdesc = &owner}, "");
  reject_instruction(m, (bytecode_insn){.kind = insn_checkcast_resolved, .classdesc = &owner}, "r");
  reject_instruction(m, (bytecode_insn){.kind = insn_newarray, .array_type = TYPE_KIND_INT}, "i");
  reject_instruction(m, (bytecode_insn){.kind = insn_anewarray_resolved, .classdesc = &owner}, "i");

  // All invocation shapes return control with the original arguments.
  method_descriptor desc = {.return_type = {.repr_kind = TYPE_KIND_INT}};
  cp_method target = {.descriptor = &desc, .my_class = &owner};
  cp_entry ref = {.methodref = {.descriptor = &desc, .resolved = &target}};
  bytecode_insn call = {.kind = insn_invokevtable_monomorphic, .args = 1, .cp = &ref,
                        .ic = &target, .ic2 = &owner};
  reject_instruction(m, call, "r");
  call.kind = insn_invokeitable_monomorphic;
  reject_instruction(m, call, "r");
  call.ic2 = nullptr;
  call.kind = insn_invokespecial_resolved;
  reject_instruction(m, call, "r");
  call.kind = insn_invokevtable_polymorphic;
  reject_instruction(m, call, "r");
  call.kind = insn_invokeitable_polymorphic;
  call.ic = &owner;
  reject_instruction(m, call, "r");
  target.access_flags = ACCESS_STATIC;
  reject_instruction(m, (bytecode_insn){.kind = insn_invokestatic_resolved, .ic = &target}, "");

  // A resolved invokedynamic site prepends the MethodHandle to its arguments.
  field_descriptor handle = {.repr_kind = TYPE_KIND_REFERENCE};
  desc.args = &handle;
  desc.args_count = 1;
  struct native_MemberName member = {.flags = MH_KIND_INVOKE_STATIC << 24, .vmtarget = &target};
  struct native_LambdaForm form = {.arity = 1, .vmentry = &member.base};
  struct native_MethodHandle mh = {.form = &form.base};
  struct native_CallSite site = {.target = &mh.base};
  bytecode_insn dynamic = {.kind = insn_invokecallsite, .args = 1, .ic = &site};
  reject_instruction(m, dynamic, "");
  member.flags = MH_KIND_INVOKE_VIRTUAL << 24;
  reject_instruction(m, dynamic, "");
  fprintf(stderr, "%d single-instruction compilation fallback checks passed\n", fallback_count);
}

#ifdef TEST_CLASSFILES
// Decode a real javac output with Bovine's parser, verifier and CFG pass.
static void check_classfile(wasm_module *output, const char *path, bool frames) {
  FILE *fp = fopen(path, "rb");
  assert(fp && fseek(fp, 0, SEEK_END) == 0);
  long len = ftell(fp);
  assert(len > 0);
  rewind(fp);
  u8 *bytes = malloc(len);
  assert(fread(bytes, 1, len, fp) == (size_t)len);
  fclose(fp);
  classdesc cls;
  heap_string error;
  assert(!parse_classfile(bytes, len, &cls, &error));
  int accepted = 0, rejected = 0, exported = 0;
  for (int i = 0; i < cls.methods_count; ++i) {
    cp_method *method = &cls.methods[i];
    bool accept = utf8_equals(method->name, "accept");
    if (frames ? (method->name.len < 5 || memcmp(method->name.chars, "frame", 5))
               : (!accept && (method->name.len < 6 || memcmp(method->name.chars, "reject", 6))))
      continue;
    assert(!analyze_method_code(method, &error));
    code_analysis *analy = method->code_analysis;
    assert(!scan_basic_blocks(method->code, analy));
    compute_dominator_tree(analy);
    assert(!attempt_reduce_cfg(analy));
    if (frames) {
      // Simulate the inline caches the interpreter installs on first use.
      // The imported allocation/checkcast helpers take an opaque class token.
      for (int pc = 0; pc < method->code->insn_count; ++pc) {
        bytecode_insn *insn = method->code->code + pc;
        switch (insn->kind) {
        case insn_new: insn->kind = insn_new_resolved; break;
        case insn_checkcast: insn->kind = insn_checkcast_resolved; break;
        case insn_anewarray: insn->kind = insn_anewarray_resolved; break;
        default: continue;
        }
        insn->classdesc = (classdesc *)0x800;
      }
      wasm_function *fn = build_frame_method(output, method);
      if (!fn)
        fprintf(stderr, "Frame method rejected: %.*s\n", fmt_slice(method->name));
      assert(fn && fn->exported && !ctx);
      fn->name = arena_make_str(&output->arena, method->name.chars, method->name.len).chars;
      exported++;
      continue;
    }
    wasm_module *module = accept ? output : wasm_module_create();
    wasm_function *fn = build_method(module, method);
    assert(!ctx);
    if (accept) {
      assert(fn && fn->exported);
      fn->name = "fromClass";
      accepted++;
    } else {
      assert(!fn && !arrlen(module->functions) && !method->jit_entry);
      wasm_module_free(module);
      rejected++;
    }
  }
  assert(frames ? exported == 16 : accepted == 1 && rejected == 11);
  free_classfile(cls);
  free(bytes);
}
#endif

int main([[maybe_unused]] int argc, [[maybe_unused]] char **argv) {
  check_order();
  wasm_module *m = wasm_module_create();
  check_fallbacks(m);
  wasm_type i = wasm_int32(), v = wasm_void();
  export_expr(m, "arrayLengthOffset", v, i, wasm_i32_const(m, kArrayLengthOffset));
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
#ifdef TEST_CLASSFILES
  assert(argc == 3);
  check_classfile(m, argv[1], false);
  check_classfile(m, argv[2], true);
  export_expr(m, "arrayDataOffset", v, i, wasm_i32_const(m, kArrayDataOffset));
  export_expr(m, "intKind", v, i, wasm_i32_const(m, TYPE_KIND_INT));
  export_expr(m, "backedgeBudget", v, i, wasm_i32_const(m, BACKEDGE_BUDGET));
#endif

  bytevector bytes = wasm_module_serialize(m);
  assert(fwrite(bytes.bytes, 1, arrlen(bytes.bytes), stdout) == (size_t)arrlen(bytes.bytes));
  arrfree(bytes.bytes);
  wasm_module_free(m);
}
