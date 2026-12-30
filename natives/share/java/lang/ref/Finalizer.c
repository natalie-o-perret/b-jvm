#include "roundrobin_scheduler.h"

#include <natives-dsl.h>
#include <sys/time.h>

DECLARE_NATIVE("java/lang/ref", Finalizer, isFinalizationEnabled, "()Z") {
  return (stack_value){.i = BJVM_ENABLE_FINALIZATION};
}

// JDK bookkeeping hook. The Java Finalizer thread has already invoked finalize().
DECLARE_NATIVE("java/lang/ref", Finalizer, reportComplete, "(Ljava/lang/Object;)V") { return value_null(); }

DECLARE_NATIVE("java/lang/ref", Reference, hasReferencePendingList, "()Z") {
  return (stack_value){.i = thread->vm->reference_pending_list != nullptr};
}

DECLARE_NATIVE("java/lang/ref", PhantomReference, refersTo0, "(Ljava/lang/Object;)Z") {
  struct native_Reference *ref = (void *)obj->obj;
  return (stack_value){.i = ref->referent == args[0].handle->obj};
}

// JDK 27 delegates Reference.get() to get0. Earlier JDKs read the field directly.
DECLARE_NATIVE("java/lang/ref", Reference, get0, "()Ljava/lang/Object;") {
  struct native_Reference *ref = (void *)obj->obj;
  return (stack_value){.obj = ref->referent};
}

DECLARE_NATIVE("java/lang/ref", Reference, refersTo0, "(Ljava/lang/Object;)Z") {
  DCHECK(argc == 1);
  struct native_Reference *ref = (void *)obj->obj;
  return (stack_value){.i = ref->referent == args[0].handle->obj};
}

DECLARE_NATIVE("java/lang/ref", Reference, clear0, "()V") {
  struct native_Reference *ref = (void *)obj->obj;
  ref->referent = nullptr;
  return value_null();
}

DECLARE_NATIVE("java/lang/ref", PhantomReference, clear0, "()V") {
  return Reference_clear0_cb0(thread, obj, args, argc);
}

DECLARE_ASYNC_NATIVE("java/lang/ref", Reference, waitForReferencePendingList, "()V",
                     locals(rr_wakeup_info wakeup_info;), invoked_methods()) {
  DEBUG_PEDANTIC_YIELD(self->wakeup_info);

  while (!thread->vm->reference_pending_list) {
    self->wakeup_info.kind = RR_WAKEUP_REFERENCE_PENDING;
    self->wakeup_info.wakeup_us = INT64_MAX;
    ASYNC_YIELD((void *)&self->wakeup_info);
    DEBUG_PEDANTIC_YIELD(self->wakeup_info);
  }

  ASYNC_END_VOID();
}

DECLARE_NATIVE("java/lang/ref", Reference, getAndClearReferencePendingList, "()Ljava/lang/ref/Reference;") {
  object list = (object)thread->vm->reference_pending_list;
  thread->vm->reference_pending_list = nullptr;
  return (stack_value){.obj = list};
}
