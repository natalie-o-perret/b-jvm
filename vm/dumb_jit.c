// The baseline JIT for WebAssembly, also known as the "dumb JIT".
//
// There is a one-to-one mapping between the operand stack/locals and WASM locals. Construction of the CFG
// structure is done using the "Stackifier" algorithm. Inlining is not yet implemented.

#include "dumb_jit.h"
#include "jit_order.h"

#include <analysis.h>
#include <arrays.h>
#include <exceptions.h>
#include <math.h>
#include <objects.h>
#include <wasm/wasm_utils.h>

typedef wasm_expression *expression;

typedef struct {
  wasm_module *module;
  wasm_value_type *params;
  wasm_value_type *locals;
  wasm_type returns;
  int next_local;
} function_builder;

static wasm_type tuple_from_array(wasm_module *module, wasm_value_type *array) {
  return wasm_make_tuple(module, array, arrlen(array));
}

void init_function_builder(wasm_module *module, function_builder *builder, const wasm_value_type *params,
                           wasm_type returns) {
  builder->module = module;
  builder->params = nullptr;
  builder->returns = returns;
  for (int i = 0; i < arrlen(params); ++i) {
    arrput(builder->params, params[i]);
  }
  builder->locals = nullptr;
  builder->next_local = arrlen(builder->params);
}

[[maybe_unused]] static int fb_new_local(function_builder *builder, wasm_value_type local) {
  int local_i = builder->next_local++;
  arrput(builder->locals, local);
  DCHECK(arrlen(builder->locals) + arrlen(builder->params) == builder->next_local);
  return local_i;
}

wasm_function *finalize_function_builder(function_builder *builder, const char *name, expression body) {
  wasm_type params = tuple_from_array(builder->module, builder->params);
  wasm_type results = builder->returns;
  wasm_type locals = tuple_from_array(builder->module, builder->locals);

  wasm_function *fn = wasm_add_function(builder->module, params, results, locals, body, name);

  arrfree(builder->params);
  arrfree(builder->locals);

  return fn;
}

typedef struct {
  // these future blocks requested a wasm block to begin here, so that
  // forward edges can be implemented with a br or br_if
  int *requested;
} bb_creations_t;

typedef struct method_jit_ctx_s {
  jit_order order;
  // Mapping from topological # to the blocks (also in topo #) which requested that a block begin here.
  bb_creations_t *creations;
  // Mapping from topological block index to a loop bjvm_wasm_expression such
  // that backward edges should continue to this loop block.
  expression *loop_headers;
  // Mapping from topological block index to a block bjvm_wasm_expression such
  // that forward edges should break out of this block.
  expression *block_ends;

  function_builder fb;
  wasm_module *module;
  int curr_pc; // program counter
  int curr_sd; // stack depth
  bool requires_interpreter;

  expression *building; // emit(...) puts expressions here
  code_analysis *analysis;

  // Slot and numeric type map to a Wasm local or -1 if not yet allocated.
  int *stack_to_local;
  int *local_to_local;

  int topo_i;
  int blockc;
} method_jit_ctx;

static _Thread_local method_jit_ctx *ctx; // current ctx

static wasm_value_type to_wasm_type(type_kind result) {
  return wasm_get_basic_type(jvm_type_to_wasm(result));
}

// Wasm numeric type opcodes are 0x7c..0x7f. Only the low two bits
// belong in a four-entry slot map.
static int slot_index(int index, wasm_value_type type) {
  DCHECK(index >= 0 && type >= WASM_TYPE_KIND_FLOAT64 && type <= WASM_TYPE_KIND_INT32);
  return (index << 2) | (type & 3);
}

static int _get_local_slot(int local_i, wasm_value_type type) {
  int i = slot_index(local_i, type);
  if (ctx->local_to_local[i] == -1) {
    ctx->local_to_local[i] = fb_new_local(&ctx->fb, type);
  }
  return ctx->local_to_local[i];
}

static int _get_stack_slot(int stack_i, wasm_value_type type) {
  int i = slot_index(stack_i, type);
  if (ctx->stack_to_local[i] == -1) {
    ctx->stack_to_local[i] = fb_new_local(&ctx->fb, type);
  }
  return ctx->stack_to_local[i];
}

static wasm_value_type type_at(int slot) {
  return to_wasm_type(ctx->analysis->stack_states[ctx->curr_pc]->entries[slot]);
}

static expression get_local(int local_i) {
  wasm_value_type type = type_at(local_i + ctx->curr_sd);
  int slot = _get_local_slot(local_i, type);
  return wasm_local_get(ctx->module, slot, (wasm_type){.val = type});
}

// Side exits need an interpreter-frame handoff and GC root map. Until
// those exist, reject compilation before publishing any code. Returning a
// placeholder keeps the surrounding expression builder valid until then.
static expression deopt() {
  ctx->requires_interpreter = true;
  return wasm_unreachable(ctx->module);
}

static expression get_stack_slot_of_type(int stack_i, wasm_value_type tk) {
  return wasm_local_get(ctx->module, _get_stack_slot(stack_i, tk), (wasm_type){.val = tk});
}

static expression get_stack(int stack_i) {
  wasm_value_type type = type_at(stack_i);
  return get_stack_slot_of_type(stack_i, type);
}

static expression get_stack_assert(int stack_i, wasm_value_type expected) {
  wasm_value_type type = type_at(stack_i);
  CHECK(type == expected);
  return get_stack_slot_of_type(stack_i, type);
}

static expression npe_and_exit() { return deopt(); }

static expression if_exception_exit() { return deopt(); }

static expression get_descriptor(expression object) {
  return wasm_load(ctx->module, WASM_OP_KIND_I32_LOAD, object, 2, offsetof(obj_header, descriptor));
}

static expression set_stack(int stack_i, expression value, wasm_value_type type) {
  return wasm_local_set(ctx->module, _get_stack_slot(stack_i, type), value);
}

static expression set_local(int local_i, expression value, wasm_value_type type) {
  return wasm_local_set(ctx->module, _get_local_slot(local_i, type), value);
}

static void emit(expression expr) { arrput(ctx->building, expr); }

static expression thread_param() { return wasm_local_get(ctx->module, 0, wasm_int32()); }

static expression spill_oops(int max_stack_i) { return deopt(); }

static expression reload_oops(int max_stack_i) { return deopt(); }

static expression load_jit_entry(expression method) {
  return wasm_load(ctx->module, WASM_OP_KIND_I32_LOAD, method, 0, offsetof(cp_method, jit_entry));
}

// Import the given function with the given signature. The function must be exported, with EMSCRIPTEN_KEEPALIVE.
static expression upcall_impl(const char *fn_name, const char *sig, expression *args, int count) {
  wasm_function *f = wasm_import_runtime_function_impl(ctx->module, fn_name, sig);
  DCHECK(strlen(sig) == (size_t)count + 1);
  return wasm_call(ctx->module, f, args, count);
}

// sizeof verifies the symbol is declared without taking a runtime address.
// Imports are resolved by export name when the generated module is loaded.
#define upcall(fn, sig, args) ((void)sizeof(&fn), upcall_impl(#fn, sig, args, sizeof(args) / sizeof(*args)))

static wasm_value_type *method_params(cp_method *method) {
  wasm_value_type *params_list = nullptr;
  arrput(params_list, WASM_TYPE_KIND_INT32);
  arrput(params_list, WASM_TYPE_KIND_INT32);
  if (!(method->access_flags & ACCESS_STATIC)) { // this
    arrput(params_list, WASM_TYPE_KIND_INT32);
  }
  for (int i = 0; i < method->descriptor->args_count; ++i) {
    arrput(params_list, to_wasm_type(method->descriptor->args[i].repr_kind));
  }
  CHECK(arrlen(params_list) == method_argc(method) + 2 /* thread, method */);
  return params_list;
}

static u32 get_method_func_type(cp_method *method) {
  wasm_value_type *params = method_params(method);
  wasm_type inputs = tuple_from_array(ctx->module, params);
  arrfree(params);
  return register_function_type(ctx->module, inputs, jvm_type_to_wasm(method->descriptor->return_type.repr_kind));
}

static expression branch_target(int pc) {
  // Iterate over blocks to find the block with the correct start pc.
  int block_i = 0;
  for (int i = 0; i < ctx->blockc; ++i) {
    if (ctx->analysis->blocks[i].start_index == pc) {
      block_i = ctx->order.block_to_topo[i];
      goto found;
    }
  }
  UNREACHABLE();
found:
  if (block_i <= ctx->topo_i) {
    // Look for a loop header so we can jump backwards
    expression loop = ctx->loop_headers[block_i];
    CHECK(loop);
    return loop;
  }
  expression blk = ctx->block_ends[block_i];
  CHECK(blk);
  return blk;
}

static expression do_exit() {
  // Return the 0 of whatever the current function's return type is
  switch (ctx->fb.returns.val) {
  case WASM_TYPE_KIND_INT32:
    return wasm_return(ctx->module, wasm_i32_const(ctx->module, 0));
  case WASM_TYPE_KIND_FLOAT32:
    return wasm_return(ctx->module, wasm_f32_const(ctx->module, 0.0f));
  case WASM_TYPE_KIND_FLOAT64:
    return wasm_return(ctx->module, wasm_f64_const(ctx->module, 0.0));
  case WASM_TYPE_KIND_INT64:
    return wasm_return(ctx->module, wasm_i64_const(ctx->module, 0));
  default:
    return wasm_return(ctx->module, nullptr);
  }
}

// Call where there is only one possible target.
static void lower_monomorphic_call(const bytecode_insn *insn) {
  bool is_monomorphic_vtable =
      insn->kind == insn_invokevtable_monomorphic || insn->kind == insn_invokeitable_monomorphic;
  bool is_invokespecial = insn->kind == insn_invokespecial_resolved;
  bool is_invokestatic = insn->kind == insn_invokestatic_resolved;

  DCHECK(is_monomorphic_vtable || is_invokespecial || is_invokestatic);

  // For this instruction, we have to de-opt if the observed class descriptor is different from the IC descriptor.
  // The interpreter caches the method in ic. Only a guarded virtual
  // call has a receiver class in ic2, which can be null on static calls.
  classdesc *ic = insn->ic2;
  cp_method *method = insn->ic;
  int argc = method_argc(method);

  expression if_null_then_npe = nullptr;
  expression if_cd_different_then_deopt = nullptr;
  if (!is_invokestatic) {
    expression receiver = get_stack(ctx->curr_sd - argc);
    expression is_null = wasm_unop(ctx->module, WASM_OP_KIND_REF_EQZ, receiver);
    if_null_then_npe = wasm_if_else(ctx->module, is_null, npe_and_exit(), nullptr, wasm_void());

    if (is_monomorphic_vtable) {
      expression cd_different = wasm_binop(ctx->module, WASM_OP_KIND_REF_NE, get_descriptor(receiver),
                                           wasm_i32_const(ctx->module, (intptr_t)ic));
      if_cd_different_then_deopt = wasm_if_else(ctx->module, cd_different, deopt(), nullptr, wasm_void());
    }
  }

  // TODO make this a direct call using a funcref if the target JIT is stable
  expression method_const = wasm_i32_const(ctx->module, (intptr_t)method);

  expression args[259];
  int arg_i = 0;
  args[arg_i++] = thread_param();
  args[arg_i++] = method_const;
  for (int j = 0; j < argc; ++j) {
    args[arg_i++] = get_stack(ctx->curr_sd - argc + j);
  }
  DCHECK(argc < 256);

  u32 functype = get_method_func_type(method);

  expression do_call = wasm_call_indirect(ctx->module, 0, load_jit_entry(method_const), args, argc + 2, functype);

  type_kind result = method->descriptor->return_type.repr_kind;
  if (result != TYPE_KIND_VOID) {
    do_call = set_stack(ctx->curr_sd - argc, do_call, to_wasm_type(result));
  }

  if (if_null_then_npe) {
    emit(if_null_then_npe);
  }
  if (if_cd_different_then_deopt) {
    emit(if_cd_different_then_deopt);
  }
  emit(spill_oops(ctx->curr_sd - argc));
  emit(do_call);
  emit(if_exception_exit()); // TODO check nothrow
  emit(reload_oops(ctx->curr_sd - argc));
}

static void lower_vtable_call(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_invokevtable_polymorphic);

  int argc = insn->args;
  expression receiver = get_stack(ctx->curr_sd - argc);
  type_kind returns = insn->cp->methodref.descriptor->return_type.repr_kind;
  size_t vtable_i = (size_t)insn->ic2;

  // Look in classdesc->vtable.methods[vtable_i] for the method
  expression exit_on_npe = wasm_if_else(ctx->module, wasm_unop(ctx->module, WASM_OP_KIND_REF_EQZ, receiver),
                                        npe_and_exit(), nullptr, wasm_void());

  expression method = get_descriptor(receiver);
  method =
      wasm_load(ctx->module, WASM_OP_KIND_I32_LOAD, method, 0, offsetof(classdesc, vtable) + offsetof(vtable, methods));
  method = wasm_load(ctx->module, WASM_OP_KIND_I32_LOAD, method, 2, (s32)(vtable_i * sizeof(void *)));

  expression args[259];
  int arg_i = 0;
  args[arg_i++] = thread_param();
  args[arg_i++] = method;
  for (int j = 0; j < argc; ++j) {
    args[arg_i++] = get_stack(ctx->curr_sd - argc + j);
  }

  emit(exit_on_npe);
  emit(spill_oops(ctx->curr_sd - insn->args));
  cp_method *resolved = insn->cp->methodref.resolved;
  expression do_call =
      wasm_call_indirect(ctx->module, 0, load_jit_entry(method), args, argc + 2, get_method_func_type(resolved));
  if (returns != TYPE_KIND_VOID) {
    do_call = set_stack(ctx->curr_sd - argc, do_call, to_wasm_type(returns));
  }
  emit(do_call);
  emit(if_exception_exit());
  emit(reload_oops(ctx->curr_sd - argc));
}

EMSCRIPTEN_KEEPALIVE
cp_method *wasm_runtime_itable_lookup(vm_thread *thread, object target, classdesc *iface, size_t itable_i,
                                             cp_method *reference) {
  DCHECK(target && iface);
  cp_method *method = itable_lookup(target->descriptor, iface, itable_i);
  if (unlikely(!method)) {
    raise_abstract_method_error(thread, reference);
  }
  return method;
}

static void lower_itable_call(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_invokeitable_polymorphic);
  // The logic here is painful so for now do an upcall to itable_lookup
  expression receiver = get_stack(ctx->curr_sd - insn->args);
  type_kind returns = insn->cp->methodref.descriptor->return_type.repr_kind;
  size_t itable_i = (size_t)insn->ic2;
  int argc = insn->args;

  expression exit_on_npe = wasm_if_else(ctx->module, wasm_unop(ctx->module, WASM_OP_KIND_REF_EQZ, receiver),
                                        npe_and_exit(), nullptr, wasm_void());
  expression itable_lookup_args[5] = {thread_param(), receiver, wasm_i32_const(ctx->module, (intptr_t)insn->ic),
                                      wasm_i32_const(ctx->module, (intptr_t)itable_i),
                                      wasm_i32_const(ctx->module, (intptr_t)insn->cp->methodref.resolved)};
  expression found_method = get_stack_slot_of_type(ctx->curr_sd, WASM_TYPE_KIND_INT32);

  emit(exit_on_npe);
  // Known unused slot
  emit(set_stack(ctx->curr_sd, upcall(wasm_runtime_itable_lookup, "iiiiii", itable_lookup_args), WASM_TYPE_KIND_INT32));
  emit(if_exception_exit()); // abstract method error
  emit(spill_oops(ctx->curr_sd));

  expression args[259];
  int arg_i = 0;
  args[arg_i++] = thread_param();
  args[arg_i++] = found_method;
  for (int j = 0; j < argc; ++j) {
    args[arg_i++] = get_stack(ctx->curr_sd - argc + j);
  }

  expression do_call = wasm_call_indirect(ctx->module, 0, load_jit_entry(found_method), args, argc + 2,
                                          get_method_func_type(insn->cp->methodref.resolved));
  if (returns != TYPE_KIND_VOID) {
    do_call = set_stack(ctx->curr_sd - argc, do_call, to_wasm_type(returns));
  }
  emit(do_call);
  emit(if_exception_exit());
  emit(reload_oops(ctx->curr_sd - insn->args));
}

static void lower_invokecallsite(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_invokecallsite);

  struct native_CallSite *cs = insn->ic;
  struct native_MethodHandle *mh = (void *)cs->target;
  struct native_LambdaForm *form = (void *)mh->form;
  struct native_MemberName *name = (void *)form->vmentry;

  method_handle_kind kind = (name->flags >> 24) & 0xf;
  if (kind == MH_KIND_INVOKE_STATIC) {
    bool returns = form->result != -1;
    // Invoke name->vmtarget with arguments mh, args
    cp_method *invoke = name->vmtarget;
    expression method_const = wasm_i32_const(ctx->module, (intptr_t)invoke);

    // GC can move both the CallSite and MethodHandle around -- so always load it from the insn->ic which is a GC root
    expression get_mh =
        wasm_load(ctx->module, WASM_OP_KIND_I32_LOAD, wasm_i32_const(ctx->module, (intptr_t)&insn->ic), 0, 0);
    get_mh = wasm_load(ctx->module, WASM_OP_KIND_I32_LOAD, get_mh, 0, offsetof(struct native_CallSite, target));

    expression args[259];
    int args_i = 0;
    args[args_i++] = thread_param();
    args[args_i++] = method_const;
    args[args_i++] = get_mh;
    // The cached arity includes the MethodHandle inserted above.
    int first = ctx->curr_sd - insn->args + 1;
    for (int i = first; i < ctx->curr_sd; ++i)
      args[args_i++] = get_stack(i);

    emit(spill_oops(first));
    expression do_call = wasm_call_indirect(ctx->module, 0, load_jit_entry(method_const), args, args_i,
                                            get_method_func_type(invoke));
    if (returns) {
      wasm_value_type tk = to_wasm_type(invoke->descriptor->return_type.repr_kind);
      do_call = set_stack(first, do_call, tk);
    }
    emit(do_call);
    emit(if_exception_exit());
    emit(reload_oops(first));
  } else {
    emit(deopt());
  }
}

EMSCRIPTEN_KEEPALIVE
object wasm_runtime_allocate_object(vm_thread *thread, classdesc *cd) {
  return AllocateObject(thread, cd, cd->instance_bytes);
}

static void lower_new_resolved(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_new_resolved);

  emit(spill_oops(ctx->curr_sd));
  expression args[2] = {thread_param(), wasm_i32_const(ctx->module, (intptr_t)insn->classdesc)};
  expression do_alloc = upcall(wasm_runtime_allocate_object, "iii", args);
  do_alloc = set_stack(ctx->curr_sd, do_alloc, WASM_TYPE_KIND_INT32);
  emit(do_alloc);
  emit(if_exception_exit());
  emit(reload_oops(ctx->curr_sd));
}

EMSCRIPTEN_KEEPALIVE
bool wasm_runtime_instanceof(object o, classdesc *cd) { return o != nullptr && instanceof(o->descriptor, cd); }

static void lower_instanceof_resolved(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_instanceof_resolved); // instanceof(obj->descriptor, insn->classdesc)

  expression args[2] = {get_stack(ctx->curr_sd - 1), wasm_i32_const(ctx->module, (intptr_t)insn->classdesc)};
  expression check = upcall(wasm_runtime_instanceof, "iii", args);
  check = set_stack(ctx->curr_sd - 1, check, WASM_TYPE_KIND_INT32);
  emit(check);
}

EMSCRIPTEN_KEEPALIVE
float wasm_runtime_frem(float a, float b) { return fmodf(a, b); }

static void lower_frem(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_frem);
  expression right = get_stack_assert(ctx->curr_sd - 1, WASM_TYPE_KIND_FLOAT32);
  expression left = get_stack_assert(ctx->curr_sd - 2, WASM_TYPE_KIND_FLOAT32);
  expression args[2] = {left, right};
  expression call = upcall(wasm_runtime_frem, "fff", args);
  emit(set_stack(ctx->curr_sd - 2, call, WASM_TYPE_KIND_FLOAT32));
}

EMSCRIPTEN_KEEPALIVE
double wasm_runtime_drem(double a, double b) { return fmod(a, b); }

static void lower_drem(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_drem);
  expression right = get_stack_assert(ctx->curr_sd - 1, WASM_TYPE_KIND_FLOAT64);
  expression left = get_stack_assert(ctx->curr_sd - 2, WASM_TYPE_KIND_FLOAT64);
  expression args[2] = {left, right};
  expression call = upcall(wasm_runtime_drem, "ddd", args);
  emit(set_stack(ctx->curr_sd - 2, call, WASM_TYPE_KIND_FLOAT64));
}

EMSCRIPTEN_KEEPALIVE
void wasm_runtime_throw_div0(vm_thread *thread) { raise_div0_arithmetic_exception(thread); }

static void lower_integral_div_rem(const bytecode_insn *insn) {
  bool is_div = insn->kind == insn_ldiv || insn->kind == insn_idiv;
  DCHECK(is_div || insn->kind == insn_lrem || insn->kind == insn_irem);
  bool is_long = insn->kind == insn_ldiv || insn->kind == insn_lrem;

  wasm_value_type type = is_long ? WASM_TYPE_KIND_INT64 : WASM_TYPE_KIND_INT32;

  // Two cases: 0 and INT_MIN / -1. This can be simplified to b == 0 ? div0 : b == -1 ? -a : a / b
  expression right = get_stack_assert(ctx->curr_sd - 1, type);
  expression left = get_stack_assert(ctx->curr_sd - 2, type);

  expression div0_args[1] = {thread_param()};
  expression div0_steps[3] = {spill_oops(0), upcall(wasm_runtime_throw_div0, "vi", div0_args), do_exit()};
  expression div0 = wasm_block(ctx->module, div0_steps, 3, wasm_void(), false);
  wasm_binary_op_kind eq = is_long ? WASM_OP_KIND_I64_EQ : WASM_OP_KIND_I32_EQ;
  expression zero = is_long ? wasm_i64_const(ctx->module, 0) : wasm_i32_const(ctx->module, 0);
  emit(wasm_if_else(ctx->module, wasm_binop(ctx->module, eq, right, zero), div0, nullptr, wasm_void()));
  if (!is_div) {
    wasm_binary_op_kind rem = is_long ? WASM_OP_KIND_I64_REM_S : WASM_OP_KIND_I32_REM_S;
    emit(set_stack(ctx->curr_sd - 2, wasm_binop(ctx->module, rem, left, right), type));
    return;
  }
  expression denom_is_neg1 =
      wasm_binop(ctx->module, eq, right, is_long ? wasm_i64_const(ctx->module, -1) : wasm_i32_const(ctx->module, -1));
  expression negate_numerator =
      wasm_binop(ctx->module, is_long ? WASM_OP_KIND_I64_SUB : WASM_OP_KIND_I32_SUB,
                 is_long ? wasm_i64_const(ctx->module, 0) : wasm_i32_const(ctx->module, 0), left);
  expression do_div = wasm_binop(ctx->module, is_long ? WASM_OP_KIND_I64_DIV_S : WASM_OP_KIND_I32_DIV_S, left, right);
  expression division =
      wasm_if_else(ctx->module, denom_is_neg1, negate_numerator, do_div, is_long ? wasm_int64() : wasm_int32());
  division = set_stack(ctx->curr_sd - 2, division, type);

  emit(division);
}

static void lower_direct_binop(const bytecode_insn *insn) {
  struct binop_entry {
    wasm_value_type lhs, rhs, result;
    wasm_binary_op_kind op;
  };

#define CASE(insn, lhs, rhs, result, op)                                                                               \
  [insn] = { WASM_TYPE_KIND_##lhs, WASM_TYPE_KIND_##rhs, WASM_TYPE_KIND_##result, WASM_OP_KIND_##op }

  struct binop_entry tbl[] = {
      CASE(insn_ladd, INT64, INT64, INT64, I64_ADD),       CASE(insn_lsub, INT64, INT64, INT64, I64_SUB),
      CASE(insn_lmul, INT64, INT64, INT64, I64_MUL),       CASE(insn_land, INT64, INT64, INT64, I64_AND),
      CASE(insn_lor, INT64, INT64, INT64, I64_OR),         CASE(insn_lxor, INT64, INT64, INT64, I64_XOR),
      CASE(insn_iadd, INT32, INT32, INT32, I32_ADD),       CASE(insn_isub, INT32, INT32, INT32, I32_SUB),
      CASE(insn_imul, INT32, INT32, INT32, I32_MUL),       CASE(insn_iand, INT32, INT32, INT32, I32_AND),
      CASE(insn_ior, INT32, INT32, INT32, I32_OR),         CASE(insn_ixor, INT32, INT32, INT32, I32_XOR),
      CASE(insn_iushr, INT32, INT32, INT32, I32_SHR_U),    CASE(insn_ishr, INT32, INT32, INT32, I32_SHR_S),
      CASE(insn_ishl, INT32, INT32, INT32, I32_SHL),       CASE(insn_fadd, FLOAT32, FLOAT32, FLOAT32, F32_ADD),
      CASE(insn_fsub, FLOAT32, FLOAT32, FLOAT32, F32_SUB), CASE(insn_fmul, FLOAT32, FLOAT32, FLOAT32, F32_MUL),
      CASE(insn_fdiv, FLOAT32, FLOAT32, FLOAT32, F32_DIV), CASE(insn_dadd, FLOAT64, FLOAT64, FLOAT64, F64_ADD),
      CASE(insn_dsub, FLOAT64, FLOAT64, FLOAT64, F64_SUB), CASE(insn_dmul, FLOAT64, FLOAT64, FLOAT64, F64_MUL),
      CASE(insn_ddiv, FLOAT64, FLOAT64, FLOAT64, F64_DIV)};

#undef CASE

  struct binop_entry entry = tbl[insn->kind];
  DCHECK(entry.op != 0);

  expression right = get_stack_assert(ctx->curr_sd - 1, entry.rhs);
  expression left = get_stack_assert(ctx->curr_sd - 2, entry.lhs);

  expression result = wasm_binop(ctx->module, entry.op, left, right);
  result = set_stack(ctx->curr_sd - 2, result, entry.result);

  emit(result);
}

static void lower_long_shiftop(const bytecode_insn *insn) {
  expression left = get_stack_assert(ctx->curr_sd - 2, WASM_TYPE_KIND_INT64);
  expression right = get_stack_assert(ctx->curr_sd - 1, WASM_TYPE_KIND_INT32);
  wasm_binary_op_kind op;
  switch (insn->kind) {
  case insn_lshl:
    op = WASM_OP_KIND_I64_SHL;
    break;
  case insn_lshr:
    op = WASM_OP_KIND_I64_SHR_S;
    break;
  case insn_lushr:
    op = WASM_OP_KIND_I64_SHR_U;
    break;
  default:
    UNREACHABLE();
  }
  right = wasm_unop(ctx->module, WASM_OP_KIND_I64_EXTEND_U_I32, right);
  expression result = wasm_binop(ctx->module, op, left, right);
  result = set_stack(ctx->curr_sd - 2, result, WASM_TYPE_KIND_INT64);
  emit(result);
}

static void lower_direct_unop(const bytecode_insn *insn) {
  struct unop_entry {
    wasm_value_type operand, result;
    wasm_unary_op_kind op;
  };

#define CASE(insn, operand, result, op)                                                                                \
  [insn] = { WASM_TYPE_KIND_##operand, WASM_TYPE_KIND_##result, WASM_OP_KIND_##op }

  struct unop_entry tbl[] = {
      CASE(insn_d2f, FLOAT64, FLOAT32, F32_DEMOTE_F64),    CASE(insn_d2i, FLOAT64, INT32, I32_TRUNC_SAT_F64_S),
      CASE(insn_d2l, FLOAT64, INT64, I64_TRUNC_SAT_F64_S), CASE(insn_f2d, FLOAT32, FLOAT64, F64_PROMOTE_F32),
      CASE(insn_f2i, FLOAT32, INT32, I32_TRUNC_SAT_F32_S), CASE(insn_f2l, FLOAT32, INT64, I64_TRUNC_SAT_F32_S),
      CASE(insn_i2b, INT32, INT32, I32_EXTEND_S_I8),       CASE(insn_i2d, INT32, FLOAT64, F64_CONVERT_S_I32),
      CASE(insn_i2f, INT32, FLOAT32, F32_CONVERT_S_I32),   CASE(insn_i2l, INT32, INT64, I64_EXTEND_S_I32),
      CASE(insn_i2s, INT32, INT32, I32_EXTEND_S_I16),      CASE(insn_l2d, INT64, FLOAT64, F64_CONVERT_S_I64),
      CASE(insn_l2f, INT64, FLOAT32, F32_CONVERT_S_I64),   CASE(insn_l2i, INT64, INT32, I32_WRAP_I64),
      CASE(insn_dneg, FLOAT64, FLOAT64, F64_NEG),          CASE(insn_fneg, FLOAT32, FLOAT32, F32_NEG)};
#undef CASE

  expression operand = get_stack_assert(ctx->curr_sd - 1, tbl[insn->kind].operand);
  expression result = wasm_unop(ctx->module, tbl[insn->kind].op, operand);
  result = set_stack(ctx->curr_sd - 1, result, tbl[insn->kind].result);
  emit(result);
}

static void lower_ineg(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_ineg);
  expression value = get_stack_assert(ctx->curr_sd - 1, WASM_TYPE_KIND_INT32);
  expression neg = wasm_binop(ctx->module, WASM_OP_KIND_I32_SUB, wasm_i32_const(ctx->module, 0), value);
  emit(set_stack(ctx->curr_sd - 1, neg, WASM_TYPE_KIND_INT32));
}

static void lower_lneg(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_lneg);
  expression value = get_stack_assert(ctx->curr_sd - 1, WASM_TYPE_KIND_INT64);
  expression neg = wasm_binop(ctx->module, WASM_OP_KIND_I64_SUB, wasm_i64_const(ctx->module, 0), value);
  emit(set_stack(ctx->curr_sd - 1, neg, WASM_TYPE_KIND_INT64));
}

static void lower_i2c(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_i2c);
  expression value = get_stack_assert(ctx->curr_sd - 1, WASM_TYPE_KIND_INT32);
  expression extend = wasm_binop(ctx->module, WASM_OP_KIND_I32_AND, value, wasm_i32_const(ctx->module, 0xffff));
  extend = set_stack(ctx->curr_sd - 1, extend, WASM_TYPE_KIND_INT32);
  emit(extend);
}

static void lower_arraylength(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_arraylength);
  expression array = get_stack_assert(ctx->curr_sd - 1, WASM_TYPE_KIND_INT32);
  expression if_npe = wasm_if_else(ctx->module, wasm_unop(ctx->module, WASM_OP_KIND_REF_EQZ, array), npe_and_exit(),
                                   nullptr, wasm_void());
  expression length = wasm_load(ctx->module, WASM_OP_KIND_I32_LOAD, array, 0, kArrayLengthOffset);
  length = set_stack(ctx->curr_sd - 1, length, WASM_TYPE_KIND_INT32);
  emit(if_npe);
  emit(length);
}

EMSCRIPTEN_KEEPALIVE
void wasm_runtime_array_oob(vm_thread *thread, int index, int length) {
  raise_array_index_oob_exception(thread, index, length);
}

static void lower_array_load_store(const bytecode_insn *insn) {
  wasm_load_op_kind load_op;
  wasm_store_op_kind store_op;
  type_kind data_type;
  switch (insn->kind) {
  case insn_iaload:
  case insn_iastore:
    load_op = WASM_OP_KIND_I32_LOAD;
    store_op = WASM_OP_KIND_I32_STORE;
    data_type = TYPE_KIND_INT;
    break;
  case insn_laload:
  case insn_lastore:
    load_op = WASM_OP_KIND_I64_LOAD;
    store_op = WASM_OP_KIND_I64_STORE;
    data_type = TYPE_KIND_LONG;
    break;
  case insn_faload:
  case insn_fastore:
    load_op = WASM_OP_KIND_F32_LOAD;
    store_op = WASM_OP_KIND_F32_STORE;
    data_type = TYPE_KIND_FLOAT;
    break;
  case insn_daload:
  case insn_dastore:
    load_op = WASM_OP_KIND_F64_LOAD;
    store_op = WASM_OP_KIND_F64_STORE;
    data_type = TYPE_KIND_DOUBLE;
    break;
  case insn_aaload:
  case insn_aastore:
    load_op = WASM_OP_KIND_I32_LOAD;
    store_op = WASM_OP_KIND_I32_STORE;
    data_type = TYPE_KIND_REFERENCE;
    break;
  case insn_baload:
  case insn_bastore:
    load_op = WASM_OP_KIND_I32_LOAD8_S;
    store_op = WASM_OP_KIND_I32_STORE8;
    data_type = TYPE_KIND_BYTE;
    break;
  case insn_caload:
  case insn_castore:
    load_op = WASM_OP_KIND_I32_LOAD16_U;
    store_op = WASM_OP_KIND_I32_STORE16;
    data_type = TYPE_KIND_CHAR;
    break;
  case insn_saload:
  case insn_sastore:
    load_op = WASM_OP_KIND_I32_LOAD16_S;
    store_op = WASM_OP_KIND_I32_STORE16;
    data_type = TYPE_KIND_SHORT;
    break;
  default:
    UNREACHABLE();
  }

  bool is_load = insn->kind == insn_iaload || insn->kind == insn_laload || insn->kind == insn_faload ||
                 insn->kind == insn_daload || insn->kind == insn_aaload || insn->kind == insn_baload ||
                 insn->kind == insn_caload || insn->kind == insn_saload;

  expression array = get_stack_assert(ctx->curr_sd - 2 - !is_load, WASM_TYPE_KIND_INT32);
  expression index = get_stack_assert(ctx->curr_sd - 1 - !is_load, WASM_TYPE_KIND_INT32);
  expression null_check = wasm_if_else(ctx->module, wasm_unop(ctx->module, WASM_OP_KIND_REF_EQZ, array), npe_and_exit(),
                                       nullptr, wasm_void());

  expression length = wasm_load(ctx->module, WASM_OP_KIND_I32_LOAD, array, 0, kArrayLengthOffset);

  expression oob_args[3] = {thread_param(), index, length};
  expression oob_steps[3] = {spill_oops(0), upcall(wasm_runtime_array_oob, "viii", oob_args), do_exit()};

  expression oob_block = wasm_block(ctx->module, oob_steps, 3, wasm_void(), false);
  expression index_check =
      wasm_if_else(ctx->module, wasm_binop(ctx->module, WASM_OP_KIND_I32_GE_U, index, length), // unsigned compare
                   oob_block, nullptr, wasm_void());

  expression size_bytes = wasm_i32_const(ctx->module, sizeof_type_kind(data_type));
  expression addr = wasm_binop(ctx->module, WASM_OP_KIND_I32_ADD, array,
                               wasm_binop(ctx->module, WASM_OP_KIND_I32_MUL, index, size_bytes));

  emit(null_check);
  emit(index_check);
  if (is_load) {
    expression load = wasm_load(ctx->module, load_op, addr, 0, kArrayDataOffset);
    load = set_stack(ctx->curr_sd - 2, load, to_wasm_type(data_type));
    emit(load);
  } else {
    expression value = get_stack_assert(ctx->curr_sd - 1, to_wasm_type(data_type));
    // TODO ArrayStoreException
    emit(wasm_store(ctx->module, store_op, addr, value, 0, kArrayDataOffset));
  }
}

// A compare is a standalone bytecode. Its result need not feed an if,
// and the next instruction may even be in another basic block. The default
// comparison result handles NaN, for which both comparisons are false.
static void lower_compare(const bytecode_insn *insn) {
  bool less_on_nan = insn->kind == insn_fcmpl || insn->kind == insn_dcmpl;
  wasm_binary_op_kind eq, ordered;
  switch (insn->kind) {
  case insn_fcmpg:
  case insn_fcmpl:
    eq = WASM_OP_KIND_F32_EQ;
    ordered = less_on_nan ? WASM_OP_KIND_F32_GT : WASM_OP_KIND_F32_LT;
    break;
  case insn_dcmpg:
  case insn_dcmpl:
    eq = WASM_OP_KIND_F64_EQ;
    ordered = less_on_nan ? WASM_OP_KIND_F64_GT : WASM_OP_KIND_F64_LT;
    break;
  default:
    DCHECK(insn->kind == insn_lcmp);
    eq = WASM_OP_KIND_I64_EQ;
    ordered = WASM_OP_KIND_I64_LT_S;
    break;
  }
  wasm_module *m = ctx->module;
  expression a = get_stack(ctx->curr_sd - 2);
  expression b = get_stack(ctx->curr_sd - 1);
  int fallback = less_on_nan ? -1 : 1;
  expression unequal = wasm_select(m, wasm_binop(m, ordered, a, b), wasm_i32_const(m, -fallback),
                                    wasm_i32_const(m, fallback));
  expression cmp = wasm_select(m, wasm_binop(m, eq, a, b), wasm_i32_const(m, 0), unequal);
  emit(set_stack(ctx->curr_sd - 2, cmp, WASM_TYPE_KIND_INT32));
}

EMSCRIPTEN_KEEPALIVE
bool wasm_runtime_checkcast(vm_thread *thread, object o, classdesc *cd) {
  if (o == nullptr || instanceof(o->descriptor, cd))
    return false;
  raise_class_cast_exception(thread, o->descriptor, cd);
  return true;
}

static void lower_checkcast_resolved(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_checkcast_resolved); // instanceof(obj->descriptor, insn->classdesc)
  expression receiver = get_stack(ctx->curr_sd - 1);
  expression args[3] = {thread_param(), receiver, wasm_i32_const(ctx->module, (intptr_t)insn->classdesc)};
  expression check = upcall(wasm_runtime_checkcast, "iiii", args);
  check = wasm_if_else(ctx->module, check, do_exit(), nullptr, wasm_void());
  emit(spill_oops(0));
  emit(check);
}

static int lower_ldc(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_ldc);

  cp_entry *ent = insn->cp;
  if (ent->kind == CP_KIND_STRING) {
    if (!ent->string.interned)
      return -1;
    expression load_string = wasm_i32_const(ctx->module, (intptr_t)&ent->string.interned);
    load_string = wasm_load(ctx->module, WASM_OP_KIND_I32_LOAD, load_string, 0, 0);
    load_string = set_stack(ctx->curr_sd, load_string, WASM_TYPE_KIND_INT32);
    emit(load_string);
  } else if (ent->kind == CP_KIND_CLASS) {
    if (!ent->class_info.vm_object)
      return -1;

    expression load_class = wasm_i32_const(ctx->module, (intptr_t)&ent->class_info.vm_object);
    load_class = wasm_load(ctx->module, WASM_OP_KIND_I32_LOAD, load_class, 0, 0);
    load_class = set_stack(ctx->curr_sd, load_class, WASM_TYPE_KIND_INT32);
    emit(load_class);
  } else {
    return -1;
  }
  return 0;
}

static void lower_constant(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_aconst_null || insn->kind == insn_iconst || insn->kind == insn_dconst ||
         insn->kind == insn_fconst || insn->kind == insn_lconst);
  switch (insn->kind) {
  case insn_aconst_null:
    emit(set_stack(ctx->curr_sd, wasm_i32_const(ctx->module, 0), WASM_TYPE_KIND_INT32));
    break;
  case insn_iconst:
    emit(set_stack(ctx->curr_sd, wasm_i32_const(ctx->module, (int)insn->integer_imm), WASM_TYPE_KIND_INT32));
    break;
  case insn_lconst:
    emit(set_stack(ctx->curr_sd, wasm_i64_const(ctx->module, insn->integer_imm), WASM_TYPE_KIND_INT64));
    break;
  case insn_fconst:
    emit(set_stack(ctx->curr_sd, wasm_f32_const(ctx->module, insn->f_imm), WASM_TYPE_KIND_FLOAT32));
    break;
  case insn_dconst:
    emit(set_stack(ctx->curr_sd, wasm_f64_const(ctx->module, insn->d_imm), WASM_TYPE_KIND_FLOAT64));
    break;
  default:
    UNREACHABLE();
  }
}

static void lower_return(const bytecode_insn *insn) {
  switch (insn->kind) {
  case insn_return:
    emit(do_exit());
    break;
  default:
    emit(wasm_return(ctx->module, get_stack(ctx->curr_sd - 1)));
    break;
  }
}

static void lower_stack_manipulation(const bytecode_insn *insn) {
  int sd = ctx->curr_sd;
  if (insn->kind == insn_pop || insn->kind == insn_pop2)
    return; // the next stack summary already reflects the pop
  if (insn->kind == insn_swap) {
    wasm_value_type top = type_at(sd - 1);
    int tmp = fb_new_local(&ctx->fb, top);
    emit(wasm_local_set(ctx->module, tmp, get_stack(sd - 1)));
    emit(set_stack(sd - 1, get_stack(sd - 2), type_at(sd - 2)));
    emit(set_stack(sd - 2, wasm_local_get(ctx->module, tmp, (wasm_type){.val = top}), top));
    return;
  }

  // Analysis has already rewritten category-2 values to single slots.
  // Save the duplicate at the top, move the intervening values right to
  // left and copy the saved slots into the gap. This works for mixed types.
  int copies = insn->kind == insn_dup2 || insn->kind == insn_dup2_x1 || insn->kind == insn_dup2_x2 ? 2 : 1;
  int shift = 0;
  if (insn->kind == insn_dup_x1 || insn->kind == insn_dup2_x1)
    shift = 1;
  if (insn->kind == insn_dup_x2 || insn->kind == insn_dup2_x2)
    shift = 2;
  for (int i = 0; i < copies; ++i) {
    int from = sd - copies + i;
    emit(set_stack(sd + i, get_stack(from), type_at(from)));
  }
  if (!shift)
    return;
  for (int i = 1; i <= shift; ++i) {
    int from = sd - copies - i;
    emit(set_stack(sd - i, get_stack(from), type_at(from)));
  }
  for (int i = 0; i < copies; ++i) {
    wasm_value_type type = type_at(sd - copies + i);
    emit(set_stack(sd - copies - shift + i, get_stack_slot_of_type(sd + i, type), type));
  }
}

static void lower_branch(const bytecode_insn *insn) {
  if (insn->kind == insn_goto) {
    emit(wasm_br(ctx->module, nullptr, branch_target(insn->index)));
    return;
  }
  wasm_binary_op_kind op;
  bool compare_zero = false;
  switch (insn->kind) {
  case insn_ifnull:
  case insn_ifeq:
    compare_zero = true;
    [[fallthrough]];
  case insn_if_acmpeq:
  case insn_if_icmpeq:
    op = WASM_OP_KIND_I32_EQ;
    break;
  case insn_ifnonnull:
  case insn_ifne:
    compare_zero = true;
    [[fallthrough]];
  case insn_if_acmpne:
  case insn_if_icmpne:
    op = WASM_OP_KIND_I32_NE;
    break;
  case insn_iflt:
    compare_zero = true;
    [[fallthrough]];
  case insn_if_icmplt:
    op = WASM_OP_KIND_I32_LT_S;
    break;
  case insn_ifge:
    compare_zero = true;
    [[fallthrough]];
  case insn_if_icmpge:
    op = WASM_OP_KIND_I32_GE_S;
    break;
  case insn_ifgt:
    compare_zero = true;
    [[fallthrough]];
  case insn_if_icmpgt:
    op = WASM_OP_KIND_I32_GT_S;
    break;
  case insn_ifle:
    compare_zero = true;
    [[fallthrough]];
  case insn_if_icmple:
    op = WASM_OP_KIND_I32_LE_S;
    break;
  default:
    UNREACHABLE();
  }

  expression left = get_stack_assert(ctx->curr_sd - (compare_zero ? 1 : 2), WASM_TYPE_KIND_INT32);
  expression right = compare_zero ? wasm_i32_const(ctx->module, 0)
                                  : get_stack_assert(ctx->curr_sd - 1, WASM_TYPE_KIND_INT32);
  expression cmp = wasm_binop(ctx->module, op, left, right);
  emit(wasm_br(ctx->module, cmp, branch_target((int)insn->index)));
  emit(wasm_br(ctx->module, nullptr, branch_target(ctx->curr_pc + 1)));
}

void lower_get_put_resolved(const bytecode_insn *insn) {
  wasm_load_op_kind load_op;
  wasm_store_op_kind store_op;
  type_kind type;

  bool is_getfield = insn->kind >= insn_getfield_B && insn->kind <= insn_getfield_L;
  bool is_putfield = insn->kind >= insn_putfield_B && insn->kind <= insn_putfield_L;
  bool is_getstatic = insn->kind >= insn_getstatic_B && insn->kind <= insn_getstatic_L;
  bool is_putstatic = insn->kind >= insn_putstatic_B && insn->kind <= insn_putstatic_L;

  switch (insn->kind) {
  default:
    UNREACHABLE();
  case insn_getfield_Z:
  case insn_putfield_Z:
  case insn_getstatic_Z:
  case insn_putstatic_Z:
    load_op = WASM_OP_KIND_I32_LOAD8_U;
    store_op = WASM_OP_KIND_I32_STORE8;
    type = TYPE_KIND_BOOLEAN;
    break;
  case insn_getfield_B:
  case insn_putfield_B:
  case insn_getstatic_B:
  case insn_putstatic_B:
    load_op = WASM_OP_KIND_I32_LOAD8_S;
    store_op = WASM_OP_KIND_I32_STORE8;
    type = TYPE_KIND_BYTE;
    break;
  case insn_getfield_C:
  case insn_putfield_C:
  case insn_getstatic_C:
  case insn_putstatic_C:
    load_op = WASM_OP_KIND_I32_LOAD16_U;
    store_op = WASM_OP_KIND_I32_STORE16;
    type = TYPE_KIND_CHAR;
    break;
  case insn_getfield_S:
  case insn_putfield_S:
  case insn_getstatic_S:
  case insn_putstatic_S:
    load_op = WASM_OP_KIND_I32_LOAD16_S;
    store_op = WASM_OP_KIND_I32_STORE16;
    type = TYPE_KIND_SHORT;
    break;
  case insn_getfield_I:
  case insn_putfield_I:
  case insn_getstatic_I:
  case insn_putstatic_I:
    load_op = WASM_OP_KIND_I32_LOAD;
    store_op = WASM_OP_KIND_I32_STORE;
    type = TYPE_KIND_INT;
    break;
  case insn_getfield_J:
  case insn_putfield_J:
  case insn_getstatic_J:
  case insn_putstatic_J:
    load_op = WASM_OP_KIND_I64_LOAD;
    store_op = WASM_OP_KIND_I64_STORE;
    type = TYPE_KIND_LONG;
    break;
  case insn_getfield_F:
  case insn_putfield_F:
  case insn_getstatic_F:
  case insn_putstatic_F:
    load_op = WASM_OP_KIND_F32_LOAD;
    store_op = WASM_OP_KIND_F32_STORE;
    type = TYPE_KIND_FLOAT;
    break;
  case insn_getfield_D:
  case insn_putfield_D:
  case insn_getstatic_D:
  case insn_putstatic_D:
    load_op = WASM_OP_KIND_F64_LOAD;
    store_op = WASM_OP_KIND_F64_STORE;
    type = TYPE_KIND_DOUBLE;
    break;
  case insn_getfield_L:
  case insn_putfield_L:
  case insn_getstatic_L:
  case insn_putstatic_L:
    load_op = WASM_OP_KIND_I32_LOAD;
    store_op = WASM_OP_KIND_I32_STORE;
    type = TYPE_KIND_REFERENCE;
    break;
  }

  expression addr;
  int offset;
  if (is_putfield || is_getfield) {
    expression receiver = get_stack_assert(ctx->curr_sd - 1 - is_putfield, WASM_TYPE_KIND_INT32);
    expression if_null_npe = wasm_if_else(ctx->module, wasm_unop(ctx->module, WASM_OP_KIND_REF_EQZ, receiver),
                                          npe_and_exit(), nullptr, wasm_void());
    emit(if_null_npe);
    addr = receiver;
    offset = (int)(intptr_t)insn->ic2;
  } else {
    addr = wasm_i32_const(ctx->module, (int)(intptr_t)insn->ic);
    offset = 0;
  }

  if (is_putfield || is_putstatic) {
    expression value = get_stack(ctx->curr_sd - 1);
    if (type == TYPE_KIND_BOOLEAN)
      value = wasm_binop(ctx->module, WASM_OP_KIND_I32_AND, value, wasm_i32_const(ctx->module, 1));
    emit(wasm_store(ctx->module, store_op, addr, value, 0, offset));
  } else {
    int store_to = is_getstatic ? ctx->curr_sd : ctx->curr_sd - 1 - is_putfield;
    emit(set_stack(store_to, wasm_load(ctx->module, load_op, addr, 0, offset), to_wasm_type(type)));
  }
}

void lower_iinc(const bytecode_insn *insn) {
  expression expr = get_local(insn->iinc.index);
  expr = wasm_binop(ctx->module, WASM_OP_KIND_I32_ADD, expr, wasm_i32_const(ctx->module, insn->iinc.const_));
  emit(set_local(insn->iinc.index, expr, WASM_TYPE_KIND_INT32));
}

void lower_local_load(const bytecode_insn *insn) {
  wasm_value_type type;
  switch (insn->kind) {
  case insn_dload:
    type = WASM_TYPE_KIND_FLOAT64;
    break;
  case insn_fload:
    type = WASM_TYPE_KIND_FLOAT32;
    break;
  case insn_aload:
  case insn_iload:
    type = WASM_TYPE_KIND_INT32;
    break;
  case insn_lload:
    type = WASM_TYPE_KIND_INT64;
    break;
  default:
    UNREACHABLE();
  }
  emit(set_stack(ctx->curr_sd, get_local(insn->index), type));
}

void lower_local_store(const bytecode_insn *insn) {
  wasm_value_type type;
  switch (insn->kind) {
  case insn_dstore:
    type = WASM_TYPE_KIND_FLOAT64;
    break;
  case insn_fstore:
    type = WASM_TYPE_KIND_FLOAT32;
    break;
  case insn_astore:
  case insn_istore:
    type = WASM_TYPE_KIND_INT32;
    break;
  case insn_lstore:
    type = WASM_TYPE_KIND_INT64;
    break;
  default:
    UNREACHABLE();
  }
  emit(set_local(insn->index, get_stack(ctx->curr_sd - 1), type));
}

EMSCRIPTEN_KEEPALIVE
obj_header *wasm_runtime_newarray(vm_thread *thread, type_kind array_type, s32 count) {
  if (unlikely(count < 0)) {
    raise_negative_array_size_exception(thread, count);
    return nullptr;
  }
  obj_header *array = CreatePrimitiveArray1D(thread, array_type, count);
  return array;
}

void lower_newarray(const bytecode_insn *insn) {
  emit(spill_oops(0));
  expression count = get_stack_assert(ctx->curr_sd - 1, WASM_TYPE_KIND_INT32);
  expression args[3] = {thread_param(), wasm_i32_const(ctx->module, insn->array_type), count};
  expression newarray = upcall(wasm_runtime_newarray, "iiii", args);
  emit(set_stack(ctx->curr_sd - 1, newarray, WASM_TYPE_KIND_INT32));

  newarray = get_stack_slot_of_type(ctx->curr_sd - 1, WASM_TYPE_KIND_INT32);
  // Return immediately if null
  emit(wasm_if_else(ctx->module, wasm_unop(ctx->module, WASM_OP_KIND_REF_EQZ, newarray), do_exit(), nullptr,
                    wasm_void()));
}

EMSCRIPTEN_KEEPALIVE
obj_header *wasm_runtime_anewarray(vm_thread *thread, classdesc *type, s32 count) {
  if (count < 0) {
    raise_negative_array_size_exception(thread, count);
    return nullptr;
  }
  obj_header *array = CreateObjectArray1D(thread, type, count);
  return array;
}

void lower_anewarray_resolved(const bytecode_insn *insn) {
  emit(spill_oops(0));
  expression count = get_stack_assert(ctx->curr_sd - 1, WASM_TYPE_KIND_INT32);
  expression args[3] = {thread_param(), wasm_i32_const(ctx->module, (intptr_t)insn->classdesc), count};
  expression newarray = upcall(wasm_runtime_anewarray, "iiii", args);
  emit(set_stack(ctx->curr_sd - 1, newarray, WASM_TYPE_KIND_INT32));

  newarray = get_stack_slot_of_type(ctx->curr_sd - 1, WASM_TYPE_KIND_INT32);
  // Return immediately if null
  emit(wasm_if_else(ctx->module, wasm_unop(ctx->module, WASM_OP_KIND_REF_EQZ, newarray), do_exit(), nullptr,
                    wasm_void()));
}

void lower_sqrt(const bytecode_insn *insn) {
  DCHECK(insn->kind == insn_sqrt);
  wasm_unary_op_kind op = insn->tos_before == TOS_FLOAT ? WASM_OP_KIND_F32_SQRT : WASM_OP_KIND_F64_SQRT;
  wasm_value_type type = insn->tos_before == TOS_FLOAT ? WASM_TYPE_KIND_FLOAT32 : WASM_TYPE_KIND_FLOAT64;
  expression value = get_stack_assert(ctx->curr_sd - 1, type);
  expression sqrt = wasm_unop(ctx->module, op, value);
  emit(set_stack(ctx->curr_sd - 1, sqrt, type));
}

static int lower_instruction(const bytecode_insn *insn) {
  switch (insn->kind) {
  default:
    return -1;
  case insn_nop:
    return 0;
  case insn_aaload:
  case insn_aastore:
  case insn_baload:
  case insn_bastore:
  case insn_caload:
  case insn_castore:
  case insn_daload:
  case insn_dastore:
  case insn_faload:
  case insn_fastore:
  case insn_iaload:
  case insn_iastore:
  case insn_laload:
  case insn_lastore:
  case insn_saload:
  case insn_sastore:
    lower_array_load_store(insn);
    return 0;
  case insn_aconst_null:
    lower_constant(insn);
    return 0;
  case insn_areturn:
  case insn_dreturn:
  case insn_freturn:
  case insn_ireturn:
  case insn_lreturn:
  case insn_return:
    lower_return(insn);
    return 0;
  case insn_arraylength:
    lower_arraylength(insn);
    return 0;
  case insn_athrow:
    // The interpreter also raises NPE for a null throwable and searches
    // local handlers. A direct store to current_exception would skip both.
    break;
  case insn_d2f:
  case insn_d2i:
  case insn_d2l:
  case insn_f2d:
  case insn_f2i:
  case insn_f2l:
  case insn_i2b:
  case insn_i2d:
  case insn_i2f:
  case insn_i2l:
  case insn_i2s:
  case insn_l2d:
  case insn_l2f:
  case insn_l2i:
  case insn_dneg:
  case insn_fneg:
    lower_direct_unop(insn);
    return 0;
  case insn_sqrt:
    lower_sqrt(insn);
    return 0;
  case insn_dadd:
  case insn_ddiv:
  case insn_dmul:
  case insn_dsub:
  case insn_fadd:
  case insn_fdiv:
  case insn_fmul:
  case insn_fsub:
  case insn_iand:
  case insn_ior:
  case insn_iadd:
  case insn_imul:
  case insn_ishl:
  case insn_ishr:
  case insn_isub:
  case insn_iushr:
  case insn_ixor:
  case insn_ladd:
  case insn_land:
  case insn_lmul:
  case insn_lor:
  case insn_lsub:
  case insn_lxor:
    lower_direct_binop(insn);
    return 0;
  case insn_dcmpg:
  case insn_dcmpl:
  case insn_fcmpg:
  case insn_fcmpl:
  case insn_lcmp:
    lower_compare(insn);
    return 0;
  case insn_drem:
    lower_drem(insn);
    return 0;
  case insn_dup:
  case insn_dup_x1:
  case insn_dup_x2:
  case insn_dup2:
  case insn_dup2_x1:
  case insn_dup2_x2:
  case insn_swap:
  case insn_pop:
  case insn_pop2:
    lower_stack_manipulation(insn);
    return 0;
  case insn_frem:
    lower_frem(insn);
    return 0;
  case insn_i2c:
    lower_i2c(insn);
    return 0;
  case insn_idiv:
  case insn_irem:
  case insn_ldiv:
  case insn_lrem:
    lower_integral_div_rem(insn);
    return 0;
  case insn_ineg:
    lower_ineg(insn);
    return 0;
  case insn_lneg:
    lower_lneg(insn);
    return 0;
  case insn_lshl:
  case insn_lshr:
  case insn_lushr:
    lower_long_shiftop(insn);
    return 0;
  case insn_monitorenter:
  case insn_monitorexit:
    break;
  case insn_anewarray:
  case insn_checkcast:
  case insn_getfield:
  case insn_getstatic:
  case insn_instanceof:
  case insn_invokedynamic:
  case insn_new:
  case insn_putfield:
  case insn_putstatic:
  case insn_invokevirtual:
  case insn_invokespecial:
  case insn_invokestatic:
    break;
  case insn_ldc:
    if (lower_ldc(insn))
      break;
    return 0;
  case insn_dload:
  case insn_fload:
  case insn_iload:
  case insn_lload:
  case insn_aload:
    lower_local_load(insn);
    return 0;
  case insn_dstore:
  case insn_fstore:
  case insn_istore:
  case insn_lstore:
  case insn_astore:
    lower_local_store(insn);
    return 0;
  case insn_goto:
  case insn_if_acmpeq:
  case insn_if_acmpne:
  case insn_if_icmpeq:
  case insn_if_icmpne:
  case insn_if_icmplt:
  case insn_if_icmpge:
  case insn_if_icmpgt:
  case insn_if_icmple:
  case insn_ifeq:
  case insn_ifne:
  case insn_iflt:
  case insn_ifge:
  case insn_ifgt:
  case insn_ifle:
  case insn_ifnonnull:
  case insn_ifnull:
    lower_branch(insn);
    return 0;
  case insn_jsr:
    break;
  case insn_iconst:
  case insn_dconst:
  case insn_fconst:
  case insn_lconst:
    lower_constant(insn);
    return 0;
  case insn_iinc:
    lower_iinc(insn);
    return 0;
  case insn_invokeinterface:
    break;
  case insn_multianewarray: // TODO implement this (probably one runtime fn for each # of dimensions + fallback)
    break;
  case insn_newarray:
    lower_newarray(insn);
    return 0;
  case insn_tableswitch: // TODO
    // lower_tableswitch(insn);
    break;
  case insn_lookupswitch:
    // lower_lookupswitch(insn);
    break;
  case insn_ret:
    break;
  case insn_anewarray_resolved:
    lower_anewarray_resolved(insn);
    return 0;
  case insn_checkcast_resolved:
    lower_checkcast_resolved(insn);
    return 0;
  case insn_instanceof_resolved:
    lower_instanceof_resolved(insn);
    return 0;
  case insn_new_resolved:
    lower_new_resolved(insn);
    return 0;
  case insn_invokevtable_monomorphic:
  case insn_invokeitable_monomorphic:
  case insn_invokespecial_resolved:
  case insn_invokestatic_resolved:
    lower_monomorphic_call(insn);
    return 0;
  case insn_invokevtable_polymorphic:
    lower_vtable_call(insn);
    return 0;
  case insn_invokeitable_polymorphic:
    lower_itable_call(insn);
    return 0;
  case insn_invokecallsite:
    lower_invokecallsite(insn);
    return 0;
  case insn_invokesigpoly:
    break;
  case insn_getfield_B:
  case insn_getfield_C:
  case insn_getfield_S:
  case insn_getfield_I:
  case insn_getfield_J:
  case insn_getfield_F:
  case insn_getfield_D:
  case insn_getfield_Z:
  case insn_getfield_L:
  case insn_putfield_B:
  case insn_putfield_C:
  case insn_putfield_S:
  case insn_putfield_I:
  case insn_putfield_J:
  case insn_putfield_F:
  case insn_putfield_D:
  case insn_putfield_Z:
  case insn_putfield_L:
  case insn_getstatic_B:
  case insn_getstatic_C:
  case insn_getstatic_S:
  case insn_getstatic_I:
  case insn_getstatic_J:
  case insn_getstatic_F:
  case insn_getstatic_D:
  case insn_getstatic_Z:
  case insn_getstatic_L:
  case insn_putstatic_B:
  case insn_putstatic_C:
  case insn_putstatic_S:
  case insn_putstatic_I:
  case insn_putstatic_J:
  case insn_putstatic_F:
  case insn_putstatic_D:
  case insn_putstatic_Z:
  case insn_putstatic_L:
    lower_get_put_resolved(insn);
    return 0;
  }

  // De-opt if we can't lower this instruction
  emit(deopt());
  return -1;
}

static void free_topo_ctx(method_jit_ctx *context) {
  jit_order_free(&context->order);
  free(context->block_ends);
  free(context->loop_headers);
  free(context->stack_to_local);
  free(context->local_to_local);
  if (context->creations) {
    for (int i = 0; i < context->blockc; ++i)
      arrfree(context->creations[i].requested);
  }
  free(context->creations);
  free(context);
}

// A loop encloses its whole dominator subtree. A forward jump needs a
// surrounding block opened at the target's immediate dominator. Multiple
// edges to the same target share one label, including explicit fallthroughs.
static method_jit_ctx *make_topo(code_analysis *analy) {
  method_jit_ctx *context = calloc(1, sizeof(*context));
  if (!context || !jit_order_build(analy, &context->order)) {
    free(context);
    return nullptr;
  }
  context->analysis = analy;
  context->blockc = analy->block_count;
  context->creations = calloc(analy->block_count, sizeof(bb_creations_t));
  context->block_ends = calloc(analy->block_count, sizeof(expression));
  context->loop_headers = calloc(analy->block_count, sizeof(expression));
  if (!context->creations || !context->block_ends || !context->loop_headers) {
    free_topo_ctx(context);
    return nullptr;
  }
  for (int i = 0; i < analy->block_count; ++i) {
    const basic_block *block = analy->blocks + i;
    int pos = context->order.block_to_topo[i];
    if (block->is_loop_header)
      arrput(context->creations[pos].requested, context->order.subtree_end[i] << 1);
    for (int j = 0; j < arrlen(block->prev); ++j) {
      if (block->prev[j] < 0 || block->prev[j] >= analy->block_count) {
        free_topo_ctx(context);
        return nullptr;
      }
      if (context->order.block_to_topo[block->prev[j]] >= pos)
        continue;
      int start = context->order.block_to_topo[block->idom];
      arrput(context->creations[start].requested, (pos << 1) | 1);
      break;
    }
  }
  return context;
}

typedef struct {
  expression ref;
  // Wasm block started here (in topological sort)
  int started_at;
  // Once we get to this basic block, close the wasm block and push the
  // expression to the stack
  int close_at;
  // Whether to emit a (loop) for this block
  bool is_loop;
} inchoate_expression;

static int cmp_ints_reverse(const void *a, const void *b) { return *(int *)b - *(int *)a; }

void free_dumb_jit_result(dumb_jit_result *result) {
  free_wasm_instantiation_result(result->instantiation);
  free(result->pc_to_oops.count);
  free(result);
}

expression compile_bb(basic_block *bb) {
  // Go instruction by instruction, if an instruction returns -1 then we're done
  ctx->building = nullptr;
  CHECK(bb->insn_count > 0);
  for (int i = 0; i < bb->insn_count; ++i) {
    ctx->curr_pc = bb->start_index + i;
    ctx->curr_sd = ctx->analysis->insn_index_to_sd[ctx->curr_pc];
    if (lower_instruction(bb->start + i) < 0 || ctx->requires_interpreter) {
      arrfree(ctx->building);
      return nullptr;
    }
  }
  expression result = arrlen(ctx->building) == 1
                          ? ctx->building[0]
                          : wasm_block(ctx->module, ctx->building, arrlen(ctx->building), wasm_void(), false);
  arrfree(ctx->building);
  return result;
}

// Keep code generation independent of Emscripten's JS module loader.
static wasm_function *build_method(wasm_module *module, cp_method *method) {
  attribute_code *code = method->code;
  code_analysis *analy = method->code_analysis;
  if (method_argc(method) > code->max_locals)
    return nullptr;
  ctx = make_topo(analy);
  if (!ctx)
    return nullptr;
  ctx->module = module;
  wasm_function *fn = nullptr;
  inchoate_expression *expr_stack = nullptr;
  expression *children = nullptr;
  size_t stack_slots = 4 * (code->max_stack + 1);
  size_t local_slots = 4 * (code->max_locals + 1);
  ctx->stack_to_local = malloc(stack_slots * sizeof(int));
  ctx->local_to_local = malloc(local_slots * sizeof(int));
  if (!ctx->stack_to_local || !ctx->local_to_local)
    goto cleanup;
  memset(ctx->stack_to_local, -1, stack_slots * sizeof(int));
  memset(ctx->local_to_local, -1, local_slots * sizeof(int));

  wasm_value_type returns = to_wasm_type(method->descriptor->return_type.repr_kind);

  wasm_value_type *params_list = method_params(method);
  init_function_builder(ctx->module, &ctx->fb, params_list, (wasm_type){.val = returns});
  for (int i = 2; i < arrlen(params_list); ++i)
    ctx->local_to_local[slot_index(i - 2, params_list[i])] = i;
  arrfree(params_list);

  // The root block encloses the entire method.
  *arraddnptr(expr_stack, 1) =
      (inchoate_expression){wasm_block(module, nullptr, 0, wasm_void(), false), 0, analy->block_count, false};

  // Iterate through each block
  for (ctx->topo_i = 0; ctx->topo_i <= analy->block_count; ++ctx->topo_i) {
    // First close off any blocks as appropriate
    int stack_count = arrlen(expr_stack);
    for (int i = stack_count - 1; i >= 0; --i) {
      inchoate_expression *expr = expr_stack + i;
      if (expr->close_at == ctx->topo_i) {
        // Take expressions i + 1 through stack_count - 1 inclusive and
        // make them the contents of the block
        arrsetlen(children, stack_count - i - 1);
        for (int j = i + 1; j < stack_count; ++j)
          children[j - i - 1] = expr_stack[j].ref;
        wasm_update_block(module, expr->ref, children, arrlen(children), wasm_void(), expr->is_loop);
        // Update the handles for blocks and loops to break to
        if (ctx->topo_i < analy->block_count)
          ctx->block_ends[ctx->topo_i] = nullptr;
        if (expr->is_loop)
          ctx->loop_headers[expr->started_at] = nullptr;
        expr->close_at = -1;
        stack_count = i + 1;
      }
    }
    arrsetlen(expr_stack, stack_count);
    // Done pushing expressions
    if (ctx->topo_i == analy->block_count)
      break;
    // Then create (block)s and (loop)s as appropriate. First create blocks
    // in reverse order of the topological order of their targets. So, if
    // at the current block we are to initiate blocks ending at block with
    // topo indices 9, 12, and 13, push the block for 13 first.
    //
    // Because blocks have a low bit of 1 in the encoding, they are larger in index and placed first.
    bb_creations_t *creations = ctx->creations + ctx->topo_i;
    if (arrlen(creations->requested) > 1)
      qsort(creations->requested, arrlen(creations->requested), sizeof(int), cmp_ints_reverse);
    for (int i = 0; i < arrlen(creations->requested); ++i) {
      int block_i = creations->requested[i];
      int is_loop = !(block_i & 1);
      block_i >>= 1;
      expression block = wasm_block(module, nullptr, 0, wasm_void(), is_loop);
      *arraddnptr(expr_stack, 1) = (inchoate_expression){block, ctx->topo_i, block_i, is_loop};
      if (is_loop)
        ctx->loop_headers[ctx->topo_i] = block;
      else
        ctx->block_ends[block_i] = block;
    }
    int block_i = ctx->order.topo_to_block[ctx->topo_i];
    basic_block *bb = analy->blocks + block_i;
    expression expr = compile_bb(bb);
    if (!expr) {
      goto cleanup;
    }
    *arraddnptr(expr_stack, 1) = (inchoate_expression){expr, ctx->topo_i, -1, false};
  }

  expression body = expr_stack[0].ref;
  // JVM return instructions return explicitly. The outer void block
  // therefore has no reachable fallthrough in a value-returning method.
  if (returns != WASM_TYPE_KIND_VOID) {
    expression steps[] = {body, wasm_unreachable(module)};
    body = wasm_block(module, steps, 2, (wasm_type){.val = returns}, false);
  }
  fn = finalize_function_builder(&ctx->fb, "run", body);
  wasm_export_function(module, fn);

cleanup:
  arrfree(children);
  arrfree(expr_stack);
  arrfree(ctx->fb.params);
  arrfree(ctx->fb.locals);
  free_topo_ctx(ctx);
  ctx = nullptr;
  return fn;
}

dumb_jit_result *dumb_jit_compile(cp_method *method, dumb_jit_options options) {
#ifndef EMSCRIPTEN
  return nullptr;
#endif

  attribute_code *code = method->code;
  code_analysis *analy = method->code_analysis;

  if (!code || !analy)
    return nullptr;

  if (scan_basic_blocks(code, analy))
    return nullptr;
  compute_dominator_tree(analy);
  int fail = attempt_reduce_cfg(analy);
  if (fail) {
    return nullptr;
  }

  wasm_module *module = wasm_module_create();
  if (!build_method(module, method)) {
    wasm_module_free(module);
    return nullptr;
  }
  wasm_instantiation_result *instantiated = wasm_instantiate_module(module, method->name.chars);
  wasm_module_free(module);
  if (instantiated->status == WASM_INSTANTIATION_FAIL) {
    free_wasm_instantiation_result(instantiated);
    return nullptr;
  }
  dumb_jit_result *result = calloc(1, sizeof(dumb_jit_result));
  if (!result) {
    free_wasm_instantiation_result(instantiated);
    return nullptr;
  }
  result->entry = instantiated->run;
  result->instantiation = instantiated;
  result->pc_to_oops.count = calloc(code->insn_count, sizeof(u16));
  if (!result->pc_to_oops.count) {
    free_dumb_jit_result(result);
    return nullptr;
  }
  result->pc_to_oops.max_pc = code->insn_count;
  return result;
}
