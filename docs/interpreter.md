# Working on the Bovine bytecode interpreter

Start at [interpret_2 in interpreter2.c](../vm/interpreter2.c). It runs a chain of
Java and native frames until the entry frame finishes or a continuation needs
the scheduler. Within a Java frame, a separate dispatch loop executes the
decoded instructions. A branch usually stays inside that loop. An invocation,
exception, return or suspension transfers control to the frame loop.

## Reading the state

| State | Where to look | What it means |
| --- | --- | --- |
| Entry frame | `entry_frame` | Boundary of this invocation of the interpreter. It stays fixed even during nested Java calls. |
| Active frame | `current_frame` | Frame whose last transfer of control the outer loop is handling. |
| Innermost frame | `thread->stack.top` | May already be the callee by the time the caller's handler returns. |
| Current instruction | `insns`, `insn`, `pc` | Decoded instruction pointer, current record and index relative to the method's code. |
| Published instruction | `frame->program_counter` | Index visible to the collector, stack traces and resumption logic after a spill. |
| Stack cursor | `sp` | One past the last logical operand, including any operand cached in a register. |
| Cached operand | `tos` | Authoritative value for the top slot in a typed handler. Memory at `sp - 1` may still contain old bits. |
| Budget | `FUEL` | Local count of fuel checks remaining. A spill publishes the value to the thread. |

The PC counts **decoded instructions**. Class-file byte offsets, decoded
indices and byte distances between decoded records are three different units.
[Analysis](../vm/analysis.c) converts a branch destination into a signed
`delta` in bytes. A branch adds it to a byte pointer. Switches use instruction
indices and adjust for the final `NEXT`. For a local access, the same field
holds a distance in stack slots from the frame header. Check the instruction
kind before interpreting any of these fields.

### Stack layout and types

The interpreter stores locals immediately before the Java frame header.
The operand stack follows it. Use [frame_locals and frame_beginning](../vm/bjvm.h)
to navigate. A native frame has a different layout. An analysed `long` or
`double` occupies one internal slot. The analyser remaps the original JVM
local indices and normalises category-dependent stack operations.

[The per-instruction summaries](../vm/analysis.h) describe the state **on
entry** to each instruction. `insn_index_to_sd[pc]` gives the operand count.
In `stack_states[pc]->entries`, the first that many items describe operands
from bottom to top. The remaining items describe locals. The offset of the
first local depends on the current stack depth, even within a basic block.

The reduced dispatch type `tos_before` chooses an implementation. `TOS_INT`
covers integral values, longs and object references. `TOS_FLOAT` and
`TOS_DOUBLE` have their own carriers. `TOS_VOID` represents an empty incoming
stack in the analysis. A `*_impl_void` helper can also run with a nonempty
stack after an adapter writes the cached value to memory. Only the full stack
summary distinguishes a reference from an integer for garbage collection.

## Following one instruction

For `iload_0, iload_1, isub, ireturn`, suppose the locals hold 9 and 4.

| Instruction | Depth on entry | Action | Depth on exit |
| --- | ---: | --- | ---: |
| First load | 0 | Read local 0, advance `sp`, forward 9 with `NEXT_INT`. | 1 |
| Second load | 1 | The adapter saves 9 before the load caches 4. | 2 |
| Subtract | 2 | Read 9 from `sp - 2` and 4 from `tos`. Decrement `sp` once and forward 5. | 1 |
| Return | 1 | Spill the returning state and return the integer carrier with value 5. | Frame exits |

The subtraction macro takes the left operand from memory and the right
operand from the cache. Reversing them passes addition tests. Use an
asymmetric operation to check operand order. Integer handlers use unsigned
intermediate arithmetic where Java requires wrapping. Division and conversion
helpers separately handle cases such as the minimum signed integer divided by
-1, infinities and NaN.

### Dispatch on native and Wasm targets

Both paths use the same handler bodies and the same conceptual tuple of
thread, frame, instruction pointer, fuel, stack cursor and typed carriers.

* In the native tail-call path, `entry_impl_void` selects a typed table.
  Handlers pass the next values directly. Signatures must remain compatible
  with the tail-call attributes. Unused carrier arguments have no meaning.
* Under Emscripten, handlers update the loop's locals via pointers and return
  `4 * kind + tos_type`. `entry_notco_impl` expands
  [interpreter2-notco.inc](../vm/interpreter2-notco.inc) into switch cases.
  Its default path calls the outlined handler. The
  [post-link step](../cmake/PostprocessWasm.cmake) uses the repository's
  Binaryen pass and the exported interpreter intrinsics for that path.
  Keep the table layout, handler ABI and postprocessor in agreement.
* `NEXT_*` consumes the current instruction and advances by one. `JMP_*`
  dispatches at the current pointer. Use it after installing a branch target
  or rewriting an instruction in place. `STACK_POLYMORPHIC_*` chooses the
  carrier from the destination's analysis after a pop exposes an operand.
* Return opcodes leave the switch directly. A Java value may equal a dispatch
  index or a suspension sentinel. The outer loop checks suspension, stack
  ownership and the pending exception before treating the value as a result.

### Compiled frame entry and deoptimisation

The browser runs the interpreter as Wasm. Emscripten builds can additionally
enable the experimental method compiler with `-DBJVM_ENABLE_JIT=ON`.
`makeVM({classpath: '/', jit: false})` disables compilation and entry into
compiled code for that VM. The bridge sets the flag before creating the first
thread. Each thread checks its own VM's flag before counting calls or using
a cached entry. The default follows the build setting. To switch during a
session, call `vm.setJitEnabled(enabled)`. The current frame continues as
it was. Disabling bypasses cached methods and pauses warmup. Re-enabling
allows reuse of those methods on the next entry.

The optional `jitLoopsOnly: true` creation policy scans each hot method once.
It looks for a backward branch spanning primitive addition, subtraction,
multiplication, division or remainder. An index increment alone does not
qualify. This is a cheap filter for workloads with many small forwarding
methods. It cannot prove how often a branch executes.

`try_compiled_frame` only enters a fresh Java frame at PC zero. Suspension,
single stepping and pending exceptions bypass compilation. On the 16th eligible
entry the VM can compile an application method in an unnamed module. It skips
platform methods, constructors, class initialisers and synchronised methods.
[The compiler](../vm/dumb_jit.c) bounds each method to 1,024 decoded
instructions and 32,768 instruction-slot pairs. Rejected methods stay
interpreted.

A compiled method borrows the active interpreter frame. Its entry receives
the thread, locals, operand stack and address of the 16-bit PC. It spills
the incoming state before an allocating helper and reloads references after
success because a collection can move their targets.

| Status | Next step |
| --- | --- |
| `JIT_RETURN` | Complete the frame. A non-void result is in operand slot zero. |
| `JIT_RESUME` | Resume the interpreter **at** the saved instruction with its original operands. Side effects before that instruction have already happened. |
| `JIT_EXCEPTION` | The helper raised an exception. Search handlers at the saved PC without executing the helper again. |

Invocations, monitor operations, unsupported bytecodes, failed null or bounds
checks and zero integer divisors transfer control before the operation. Loops
also transfer control when the backedge budget runs out. The interpreter then
owns the remainder of that frame. [The JIT tests](../test/jit/README.md)
check the frame state in Node and exercise resumption in Chromium.

## When the interpreter publishes state

An allocation, class initialisation, linking operation, error constructor
or managed callback may let the collector inspect the frame. Publish the
state described by the **current** PC before mutating the stack in ways that
would disagree with that summary.

1. With a cached operand, use `SPILL(tos)` to write the PC, budget and top
   slot. `SPILL_VOID` writes only the first two. It assumes all live operands
   are already visible in memory.
2. Keep any additional live managed object in a scanned slot or a handle.
   Pair `make_handle` with `drop_handle` on all completion and error paths.
   If a helper can suspend, retain the handle for the entire suspension.
3. After a possible collection, reread references from the updated slots or
   handles. `RELOAD(tos)` only refreshes the cached operand. Recompute any
   interior pointer derived from a moved object too.
4. Check for an exception or an incomplete future before consuming operands
   or publishing a successful result.

[push_thread_roots in gc.c](../vm/gc.c) walks frames from the innermost
outwards. A caller's outgoing arguments become the callee's first locals.
The collector bounds its scan of the caller's operands to avoid updating
shared slots twice. A callee may already have reused an argument slot for a
different type. Native frames are skipped by the Java stack-summary walk.
Thread handles, the pending exception and preallocated errors are among the
separately visited roots. A raw pointer saved in arbitrary C storage or in a
continuation union gets no automatic relocation.

## Calls, returns and failures

A cold `getstatic` is a compact example of resolution. The handler spills
and runs `TryResolve`. The resolver finds the field, checks static access,
initialises the declaring class and records the typed opcode and field
address. The handler redispatches at the same PC. Only the resolved handler
pushes a value. Running the same code again exercises the cached path.

At a monomorphic virtual call site, compare the receiver class with the guard
in `ic2`. A mismatch rewrites the site for table lookup and retries without
consuming its arguments. The meanings of `ic` and `ic2` are specific to the
current opcode. Include two receiver classes in a test to force that change.

A successful `push_frame` changes the thread's top. The caller stays at the
invoke instruction. The frame loop enters the callee and processes its
synchronisation and Java or native execution. On normal completion the
return carrier is deposited at the beginning of the outgoing argument area.
The caller advances past the invoke, then reconstructs its depth from
analysis. Void returns expose no new operand. Floating returns preserve the
bit pattern with `memcpy`.

For an exception, the saved invoke PC remains inside the caller's protected
range. `find_exception_handler` examines table entries in order, with an
inclusive start and exclusive end. The first matching type or catch-all
wins. The handler starts with the exception as its sole operand, and the
thread's pending exception is cleared. Otherwise the frame exits, releasing
its method monitor if needed. The search continues in the caller until a
handler or the entry boundary is reached. A ready future may still have a
pending exception.

## Suspension and resumption

A continuation records the suspended frame, operation tag, wakeup information
and any operation-specific context. The growable continuation stack belongs
to the VM thread. Pushing can relocate its backing array. Copy the context
before invoking a helper that can push again. The entry and suspended frames
carry the suspension marker. Intermediate callers remain at their invokes.

| Continuation | Who resumes it | What happens when ready |
| --- | --- | --- |
| `CONT_RESOLVE` | `async_resume_impl_void` | Retry the resolved operation at the same PC. |
| `CONT_RESUME_INSN` | `async_resume_impl_void` | Re-enter the interrupted instruction with the typed cache restored. |
| `CONT_DEBUGGER_PAUSE` | `async_resume_impl_void` | Re-enter at the stopped instruction. |
| `CONT_MONITOR_ENTER` | `async_resume_impl_void` | After acquisition, consume the object and advance once. |
| `CONT_INVOKESIGPOLY` | `async_resume_impl_void` | Finish the signature-polymorphic invocation and advance once. |
| `CONT_RUN_NATIVE` | Native branch of `interpret_2` | Complete the native frame with its saved context. |
| `CONT_SYNCHRONIZED_METHOD` | `do_entry_synchronization` | Finish acquiring the method monitor before running the body. |

For a contended `monitorenter`, the first attempt publishes the object and
saves the acquire context. The scheduler sees `FUTURE_NOT_READY`. A retry
may still block. In that case the updated context and wakeup are pushed
again and the PC stays fixed. Once ready, the resume path derives `sp` from
the next instruction's depth. Retrying the bytecode after a successful
acquisition would acquire the monitor twice.

Fuel checks bound uninterrupted execution at selected control transfers.
Exhaustion returns to the frame loop. `refuel_check` replenishes the budget
and considers the deadline in microseconds. Synchronous nesting suppresses a
scheduler yield. When the deadline has passed, the thread records a yielding
wakeup and a continuation at the interrupted instruction. Otherwise the loop
re-enters directly.

## Extending and testing a handler

1. Check the decoded kind in [classfile.h](../vm/classfile.h) and the decoder
   in [classfile.c](../vm/classfile.c). Specify operand order, result type,
   branch destinations and exceptions. For a cached form, identify who
   installs the new kind and any metadata it requires.
2. Update [analysis.c](../vm/analysis.c) for stack effect, local mappings,
   input types and successor states. Include any reference live during a
   slow path. Check both branch successors and exception entries.
3. Implement each legal incoming carrier. Use `FORWARD_TO_NULLARY` for a
   memory-based helper when appropriate. Populate the applicable jump tables
   at the end of `interpreter2.c`. Choose inline cases in the Wasm include
   separately. Outlined execution must preserve the state the loop reloads.
4. Test cold and warm execution, an asymmetric input, an exceptional input
   and a second operation that consumes the result. Add a Java fixture under
   `test/test_files` and a matching `run_test_case` assertion in
   [tests.cc](../test/tests.cc). For a suspension, check both immediate and
   repeated pending outcomes, then verify the side effect happened once.
5. For an operation the JIT leaves to the interpreter, test the saved PC,
   incoming stack, locals and any earlier effects. Reject the whole method
   if it cannot be resumed safely.

### Focused checks

Use a separate configured build directory with `BUILD_TESTING=ON`. The tests
look up fixture paths relative to the repository's `test` directory. For
example, with a native build configured in `out/native`, run these commands
from the repository root.

```sh
cmake --build out/native --target tests
cd test
export BOOT_CLASSPATH="$PWD/jdk23.jar"
../out/native/test/tests --test-case="Passing long to method calls,ArithmeticException,Numeric conversions"
../out/native/test/tests --test-case="Multithreading,Thread sleep interruption,Deep recursion in GC"
```

With a postprocessed Emscripten test build in `out/web`, run the same filters
from `test` using `node ../out/web/test/tests.js`. The
[async tests](../test/async-test.cc) cover the underlying continuation macros.
The [analysis tests](../test/analysis-tests.cc) exercise verified input.
Neither replaces executing the changed bytecode in both dispatch paths.

### Finding a regression

* For a wrong arithmetic result, stop in the typed handler and inspect
  `pc`, `sp - frame->stack`, `tos` and `(sp - 2)->l` for a binary integer
  operation. Compare the next depth with `insn_index_to_sd`.
* For a crash after allocation, compare the published PC and reference
  entries with the slots seen by `push_thread_roots`. Check cached pointers
  again after the helper returns.
* For a skipped or repeated operation, break on `async_stack_push`,
  `async_stack_pop` and `async_resume_impl_void`. Record the continuation tag,
  frame identity, PC, `advance_pc` and future status on each visit.
* For a browser-only failure, compare the packed handler index with the
  decoded kind and carrier. Determine whether the switch took an inline case
  or the outlined path. Verify that postprocessing ran on the final Wasm file.
* For a lost catch, check the throwing PC in the callee and the still-saved
  invoke PC in its caller before inspecting the exception type.
