//
// Created by Cowpox on 2/15/25.
//

#ifndef DUMB_JIT_H
#define DUMB_JIT_H

#include "bjvm.h"
#include "util.h"

#include <wasm/wasm_utils.h>

// A compiled method borrows the current interpreter frame. Only JIT_RETURN
// finishes the frame. The other statuses preserve its decoded PC and all
// live values for the interpreter or exception dispatcher.
typedef enum { JIT_RETURN, JIT_RESUME, JIT_EXCEPTION } jit_status;

typedef int (*jit_frame_entry)(vm_thread *thread, stack_value *locals, stack_value *stack, u16 *pc);

typedef struct dumb_jit_result {
  jit_frame_entry entry;
  wasm_instantiation_result *instantiation;
} dumb_jit_result;

typedef struct {

} dumb_jit_options;

dumb_jit_result *dumb_jit_compile(cp_method *method, dumb_jit_options options);
void free_dumb_jit_result(dumb_jit_result *result);

#endif // DUMB_JIT_H
