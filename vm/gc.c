// Garbage collection

#include "analysis.h"
#include "arrays.h"
#include "bjvm.h"
#include "cached_classdescs.h"

#include <gc.h>
#include <roundrobin_scheduler.h>

// Allocation starts are 8-byte aligned. Each page of this index covers
// 512 heap bytes. Rank within a page gives the slot in new_location, so
// updating a reference does not require a binary search per field.
typedef struct {
  u64 live;
  u64 monitors;
  size_t first;
} relocation_page;

typedef struct gc_ctx {
  vm *vm;

  // Vector of pointer to things to rewrite
  object **roots;

  relocation_page *pages;
  size_t page_count;
  size_t live_count;
  object *new_location;
  object *worklist; // should contain a reachable object exactly once over its lifetime

  classdesc *Reference;
#if BJVM_ENABLE_FINALIZATION
  classdesc *Finalizer;
  classdesc *PhantomReference;
  struct native_Reference **finalizers;
  u64 *strong;
#endif
} gc_ctx;

int in_heap(const vm *vm, object field) {
  return (uintptr_t)field - (uintptr_t)vm->heap < vm->heap_used;
}

#define lengthof(x) (sizeof(x) / sizeof(x[0]))
#define PUSH_ROOT(x)                                                                                                   \
  {                                                                                                                    \
    __typeof(x) v = (x);                                                                                               \
    if (*v && in_heap(ctx->vm, (void *)*v)) {                                                                          \
      check_duplicate_root(ctx, (object *)v);                                                                          \
      arrput(ctx->roots, (object *)v);                                                                                 \
    }                                                                                                                  \
  }

void check_duplicate_root([[maybe_unused]] gc_ctx *ctx, [[maybe_unused]] object *root) {
#if 0
  for (int i = 0; i < arrlen(ctx->roots); ++i) {
    if (ctx->roots[i] == root) {
      fprintf(stderr, "Duplicate root %p\n", root);
      CHECK(false);
    }
  }
#endif
}

static void enumerate_reflection_roots(gc_ctx *ctx, classdesc *desc) {
  // Push the mirrors of this base class and all of its array types
  PUSH_ROOT(&desc->classloader);
  PUSH_ROOT(&desc->linkage_error);

  classdesc *array = desc;
  while (array) {
    PUSH_ROOT(&array->mirror);
    PUSH_ROOT(&array->cp_mirror);
    array = array->array_type;
  }

  // A method and its constructor mirror share a union slot. Forwarding it
  // twice can mistake its new address for a different object in the old heap.
  for (int i = 0; i < desc->methods_count; ++i) {
    PUSH_ROOT(&desc->methods[i].reflection_method);
  }

  // Push all the field mirrors
  for (int i = 0; i < desc->fields_count; ++i) {
    PUSH_ROOT(&desc->fields[i].reflection_field);
  }

  // Push all resolved MethodType objects
  if (desc->pool) {
    for (int i = 0; i < desc->pool->entries_len; ++i) {
      cp_entry *ent = desc->pool->entries + i;
      if (ent->kind == CP_KIND_METHOD_HANDLE) {
        PUSH_ROOT(&ent->method_handle.resolved_mt);
      } else if (ent->kind == CP_KIND_INVOKE_DYNAMIC) {
        PUSH_ROOT(&ent->indy_info.resolved_mt);
      } else if (ent->kind == CP_KIND_METHOD_TYPE) {
        PUSH_ROOT(&ent->method_type.resolved_mt);
      } else if (ent->kind == CP_KIND_STRING) {
        PUSH_ROOT(&ent->string.interned);
      } else if (ent->kind == CP_KIND_CLASS) {
        PUSH_ROOT(&ent->class_info.vm_object);
      } else if (ent->kind == CP_KIND_FIELD_REF) {
        PUSH_ROOT(&ent->field.linkage_error);
      } else if (ent->kind == CP_KIND_METHOD_REF || ent->kind == CP_KIND_INTERFACE_METHOD_REF) {
        PUSH_ROOT(&ent->methodref.linkage_error);
      }
    }
  }

  // Push all CallSite objects
  for (int i = 0; i < desc->indy_insns_count; ++i) {
    bytecode_insn *insn = desc->indy_insns[i];
    PUSH_ROOT(&insn->ic);
  }

  // Push all ICed method type objects
  for (int i = 0; i < arrlen(desc->sigpoly_insns); ++i) {
    bytecode_insn *insn = desc->sigpoly_insns[i];
    PUSH_ROOT(&insn->ic2);
  }
}

static void push_thread_roots(gc_ctx *ctx, vm_thread *thr) {
  PUSH_ROOT(&thr->thread_obj);
  PUSH_ROOT(&thr->current_exception);

  // To prevent double GC roots on shared stuff, we start from the highest address (innermost) frames and walk down,
  // keeping track of the minimum address we have scanned for references.

  uintptr_t min_frame_addr_scanned = UINTPTR_MAX;

  stack_frame *frame = thr->stack.top;
  while (frame) {
    if (is_frame_native(frame)) {
      frame = frame->prev;
      continue;
    }

    code_analysis *analy = frame->method->code_analysis;
    // List of stack and local values which are references.

    // Because we share passed arguments between frames (the outgoing n arguments from frame 1, on its stack, become
    // the first n locals of frame 2), we need to be careful not to scan the same memory for roots twice. This is
    // where min_frame_addr_scanned comes in.

    // Visualization of the situation:          ↓ min_frame_addr_scanned
    // ┌───────────────┬─────────────┬──────────┬───────────┐
    // │Frame #1 locals│Fr.1 metadata│     Fr.1 stack       │
    // └───────────────┴─────────────┴──────────┼─ shared  ─┴─────────┬─────────────────
    //                only scan this ←─────────→│     Fr.2 locals     │ Fr.2 metadata ...
    //             part of Fr1's stack          └─────────────────────┴─────────────────

    stack_summary *ss = analy->stack_states[frame->program_counter];
    int i = 0;
    for (; i < ss->stack; ++i) {
      if (ss->entries[i] != TYPE_KIND_REFERENCE)
        continue;
      object *val = &frame->stack[i].obj;
      if ((uintptr_t)val >= min_frame_addr_scanned) { // see above
        continue;
      }
      PUSH_ROOT(val);
    }

    // Scan the locals
    for (int local_i = 0; i < ss->locals + ss->stack; ++i, ++local_i) {
      if (ss->entries[i] != TYPE_KIND_REFERENCE)
        continue;
      PUSH_ROOT(&frame_locals(frame)[local_i].obj);
    }

    min_frame_addr_scanned = (uintptr_t)frame_locals(frame);
    frame = frame->prev;
  }

  // Non-null local handles
  for (int i = 0; i < thr->handles_capacity; ++i) {
    PUSH_ROOT(&thr->handles[i].obj);
  }

  // Preallocated exceptions
  PUSH_ROOT(&thr->out_of_mem_error);
  PUSH_ROOT(&thr->stack_overflow_error);
}

static void major_gc_enumerate_gc_roots(gc_ctx *ctx) {
  vm *vm = ctx->vm;
  if (vm->primitive_classes[0]) {
    for (size_t i = 0; i < lengthof(vm->primitive_classes); ++i) {
      enumerate_reflection_roots(ctx, vm->primitive_classes[i]);
    }
  }

  // JS Handles
  for (int i = 0; i < arrlen(vm->js_handles); ++i) {
    PUSH_ROOT(&vm->js_handles[i]);
  }

  // Pending references
  PUSH_ROOT(&vm->reference_pending_list);

  // Static fields of classes
  hash_table_iterator it;
  char *key;
  size_t key_len;
  for (int classloader_i = 0; classloader_i < arrlen(vm->active_classloaders); classloader_i++) {
    classloader *cl = vm->active_classloaders[classloader_i];
    PUSH_ROOT(&cl->java_mirror);
    it = hash_table_get_iterator(&cl->modules);
    module *mod;
    while (hash_table_iterator_has_next(it, &key, &key_len, (void **)&mod)) {
      PUSH_ROOT(&mod->reflection_object);
      hash_table_iterator_next(&it);
    }
    it = hash_table_get_iterator(&cl->loaded);
    classdesc *desc;
    while (hash_table_iterator_has_next(it, &key, &key_len, (void **)&desc)) {
      if (desc->static_references) {
        for (size_t i = 0; i < desc->static_references->count; ++i) {
          u16 offs = desc->static_references->slots_unscaled[i];
          object *root = ((object *)desc->static_fields) + offs;
          PUSH_ROOT(root);
        }
      }

      // Also, push things like Class, Method and Constructors
      enumerate_reflection_roots(ctx, desc);
      hash_table_iterator_next(&it);
    }
  }

  // main thread group
  PUSH_ROOT(&vm->main_thread_group);

  // Stack and local variables on active threads
  for (int thread_i = 0; thread_i < arrlen(vm->active_threads); ++thread_i) {
    vm_thread *thr = vm->active_threads[thread_i];
    push_thread_roots(ctx, thr);
  }

  // Interned strings (TODO remove)
  it = hash_table_get_iterator(&vm->interned_strings);
  object str;
  while (hash_table_iterator_has_next(it, &key, &key_len, (void **)&str)) {
    PUSH_ROOT(&it.current->data);
    hash_table_iterator_next(&it);
  }

  // Scheduler roots
  if (vm->scheduler) {
    rr_scheduler_enumerate_gc_roots(vm->scheduler, &ctx->roots);
  }
}

static bool record_allocation(gc_ctx *ctx, const void *address, bool monitor) {
  size_t offset = (uintptr_t)address - (uintptr_t)ctx->vm->heap;
  DCHECK(offset < ctx->vm->heap_used && offset % 8 == 0);
  relocation_page *page = &ctx->pages[offset / 512];
  u64 bit = (u64)1 << (offset / 8 % 64);
  if (page->live & bit)
    return false;
  ctx->live_count++;
  page->live |= bit;
  if (monitor)
    page->monitors |= bit;
  return true;
}

// The index doubles as the mark set. Object and monitor headers stay untouched.
static void enqueue(gc_ctx *ctx, object obj) {
  if (obj && in_heap(ctx->vm, obj) && record_allocation(ctx, obj, false))
    arrput(ctx->worklist, obj);
}

static void mark_reachable(gc_ctx *ctx, object obj) {
  if (has_expanded_data(&obj->header_word))
    record_allocation(ctx, obj->header_word.expanded_data, true);

  // Visit all instance fields
  classdesc *desc = obj->descriptor;
  if (desc->kind == CD_KIND_ORDINARY) {
    reference_list *refs = desc->instance_references;
    size_t i = 0;
    if (instanceof(desc, ctx->Reference)) {
      ++i; // skip the 'referent' field
#if BJVM_ENABLE_FINALIZATION
      if (desc == ctx->Finalizer) {
        struct native_Reference *ref = (void *)obj;
        if (ref->next)
          enqueue(ctx, ref->referent); // Inactive, but not yet processed by the finalizer thread.
        else if (ref->referent)
          arrput(ctx->finalizers, ref);
      }
#endif
    }

    for (; i < refs->count; ++i) {
      object field_obj = *((object *)obj + refs->slots_unscaled[i]);
      enqueue(ctx, field_obj);
    }
  } else if (desc->kind == CD_KIND_ORDINARY_ARRAY || (desc->kind == CD_KIND_PRIMITIVE_ARRAY && desc->dimensions > 1)) {
    // Visit all components
    int arr_len = ArrayLength(obj);
    for (int i = 0; i < arr_len; ++i) {
      object arr_element = ReferenceArrayLoad(obj, i);
      enqueue(ctx, arr_element);
    }
  }
}

size_t size_of_object(object obj) {
  if (obj->descriptor->kind == CD_KIND_ORDINARY) {
    return obj->descriptor->instance_bytes;
  }
  if (obj->descriptor->kind == CD_KIND_ORDINARY_ARRAY) {
    return kArrayDataOffset + ArrayLength(obj) * sizeof(void *);
  }
  return kArrayDataOffset + ArrayLength(obj) * sizeof_type_kind(obj->descriptor->primitive_component);
}

// A zero bit denotes an unreachable allocation. This must remain distinct
// from a valid object forwarded to offset zero (including for weak refs).
static object forwarded(const gc_ctx *ctx, const void *address) {
  size_t offset = (uintptr_t)address - (uintptr_t)ctx->vm->heap;
  if (offset >= ctx->vm->heap_used || offset % 8)
    return nullptr;
  const relocation_page *page = &ctx->pages[offset / 512];
  u64 bit = (u64)1 << (offset / 8 % 64);
  if (!(page->live & bit))
    return nullptr;
  return ctx->new_location[page->first + __builtin_popcountll(page->live & (bit - 1))];
}

static bool relocate_object(const gc_ctx *ctx, object *obj) {
  if (!*obj)
    return true;
  object to = forwarded(ctx, *obj);
  if (to)
    *obj = to;
  return to != nullptr;
}

static void enqueue_pending(vm *vm, struct native_Reference *ref) {
  ref->discovered = (object)vm->reference_pending_list;
  vm->reference_pending_list = ref;
}

static void drain_worklist(gc_ctx *ctx) {
  while (arrlen(ctx->worklist)) {
    object obj = arrpop(ctx->worklist);
    mark_reachable(ctx, obj);
  }
}

#if BJVM_ENABLE_FINALIZATION
static bool was_reachable(const gc_ctx *ctx, object obj) {
  size_t offset = (uintptr_t)obj - (uintptr_t)ctx->vm->heap;
  u64 bits = ctx->strong ? ctx->strong[offset / 512] : ctx->pages[offset / 512].live;
  return (bits & ((u64)1 << (offset / 8 % 64))) != 0;
}

static void retain_finalizable(gc_ctx *ctx) {
  // Select all unreachable finalizers before tracing any of their referents,
  // so cycles are handled together and weak references are cleared first.
  int n = 0;
  for (int i = 0; i < arrlen(ctx->finalizers); ++i) {
    struct native_Reference *ref = ctx->finalizers[i];
    if (!was_reachable(ctx, ref->referent))
      ctx->finalizers[n++] = ref;
  }
  if (!n) {
    arrfree(ctx->finalizers);
    return;
  }
  arrsetlen(ctx->finalizers, n);
  ctx->strong = malloc(ctx->page_count * sizeof(*ctx->strong));
  CHECK(ctx->strong);
  for (size_t i = 0; i < ctx->page_count; ++i)
    ctx->strong[i] = ctx->pages[i].live;
  for (int i = 0; i < n; ++i)
    enqueue(ctx, ctx->finalizers[i]->referent);
  drain_worklist(ctx);
}
#endif

static void relocate_instance_fields(gc_ctx *ctx) {
  size_t index = 0;
  for (size_t i = 0; i < ctx->page_count; ++i) {
    const relocation_page *page = &ctx->pages[i];
    for (u64 bits = page->live; bits; bits &= bits - 1) {
      object obj = ctx->new_location[index++];
      if ((bits & -bits) & page->monitors)
        continue;
      if (has_expanded_data(&obj->header_word)) {
        monitor_data *monitor = (void *)forwarded(ctx, obj->header_word.expanded_data);
        CHECK(monitor);
        obj->header_word.expanded_data = monitor;
      }

      if (obj->descriptor->kind == CD_KIND_ORDINARY) {
        classdesc *desc = obj->descriptor;
        reference_list *refs = desc->instance_references;

        bool is_ref = instanceof(desc, ctx->Reference);
        size_t j = is_ref ? 1 : 0;

        for (; j < refs->count; ++j) {
          object *field = (object *)obj + refs->slots_unscaled[j];
          relocate_object(ctx, field);
        }

        if (is_ref) {
          DCHECK(refs->count >= 1);
          object *referent = (object *)obj + refs->slots_unscaled[0];
          bool clear = false;
#if BJVM_ENABLE_FINALIZATION
          // Weak/soft references see pre-finalization reachability. Phantom
          // references and cleaners must wait until after finalization.
          if (ctx->strong && *referent && desc != ctx->Finalizer &&
              !(ctx->PhantomReference && instanceof(desc, ctx->PhantomReference)))
            clear = !was_reachable(ctx, *referent);
#endif
          if (clear || !relocate_object(ctx, referent)) {
            struct native_Reference *as_ref = (void *)obj;
            as_ref->referent = nullptr;
            if (!as_ref->discovered)
              enqueue_pending(ctx->vm, as_ref);
          }
        }
      } else if (obj->descriptor->kind == CD_KIND_ORDINARY_ARRAY ||
                 (obj->descriptor->kind == CD_KIND_PRIMITIVE_ARRAY && obj->descriptor->dimensions > 1)) {
        int arr_len = ArrayLength(obj);
        for (int j = 0; j < arr_len; ++j) {
          object *field = (object *)ArrayData(obj) + j;
          relocate_object(ctx, field);
        }
      }
    }
  }
}

#if DCHECKS_ENABLED
#define NEW_HEAP_EACH_GC 1
#else
#define NEW_HEAP_EACH_GC 0
#endif

void major_gc(vm *vm) {
  // TODO wait for all threads to get ready (for now we'll just call this from
  // an already-running thread)
  gc_ctx ctx = {.vm = vm, .Reference = cached_classes(vm)->reference};
  ctx.page_count = (vm->heap_used / 512) + !!(vm->heap_used % 512);
  ctx.pages = calloc(ctx.page_count, sizeof(*ctx.pages));
  CHECK(ctx.pages || !ctx.page_count);
  major_gc_enumerate_gc_roots(&ctx);

  // Mark phase
  for (int i = 0; i < arrlen(ctx.roots); ++i) {
    enqueue(&ctx, *ctx.roots[i]);
  }

#if BJVM_ENABLE_FINALIZATION
  ctx.Finalizer = hash_table_lookup(&vm->bootstrap_classloader->loaded, "java/lang/ref/Finalizer", -1);
  ctx.PhantomReference = hash_table_lookup(&vm->bootstrap_classloader->loaded, "java/lang/ref/PhantomReference", -1);
#endif
  drain_worklist(&ctx);
#if BJVM_ENABLE_FINALIZATION
  retain_finalizable(&ctx);
#endif
  arrfree(ctx.worklist);
  ctx.new_location = malloc(ctx.live_count * sizeof(object));
  CHECK(ctx.new_location || !ctx.live_count);

  // Create a new heap of the same size so ASAN can enjoy itself
#if NEW_HEAP_EACH_GC
  u8 *new_heap = aligned_alloc(4096, align_up(vm->heap_capacity, 4096));
  CHECK(new_heap);
  u8 *end = new_heap + vm->heap_capacity;
#else
  u8 *new_heap = vm->heap, *end = vm->heap + vm->heap_capacity;
#endif

  u8 *write_ptr = new_heap;

  // Enumerate low bits first, keeping source order for in-place compaction.
  // Never read a moved object's old header when rewriting references.
  size_t index = 0;
  for (size_t i = 0; i < ctx.page_count; ++i) {
    relocation_page *page = &ctx.pages[i];
    page->first = index;
    for (u64 bits = page->live; bits; bits &= bits - 1) {
      size_t offset = i * 512 + 8 * __builtin_ctzll(bits);
      object obj = (void *)(vm->heap + offset);
      bool monitor = (bits & -bits) & page->monitors;
      size_t size = align_up(monitor ? sizeof(monitor_data) : size_of_object(obj), 8);
      DCHECK(write_ptr + size <= end);
      memmove(write_ptr, obj, size);
      ctx.new_location[index++] = (object)write_ptr;
      write_ptr += size;
    }
  }
  DCHECK(index == ctx.live_count);

  // Go through all static and instance fields and rewrite in place

  // this must come first because we read the pending reference list during collection, which is a static root
  for (int i = 0; i < arrlen(ctx.roots); ++i) {
    object *obj = ctx.roots[i];
    relocate_object(&ctx, obj);
  }
  relocate_instance_fields(&ctx);
#if BJVM_ENABLE_FINALIZATION
  for (int i = 0; i < arrlen(ctx.finalizers); ++i) {
    struct native_Reference *ref = (void *)forwarded(&ctx, ctx.finalizers[i]);
    ref->next = (object)ref; // FinalReference.get requires an inactive reference.
    enqueue_pending(vm, ref);
  }
  arrfree(ctx.finalizers);
  free(ctx.strong);
#endif

  free(ctx.pages);
  free(ctx.new_location);
  arrfree(ctx.roots);

#if NEW_HEAP_EACH_GC
  free(vm->heap);
#endif

  vm->heap = new_heap;
  vm->heap_used = align_up(write_ptr - new_heap, 8);
}
