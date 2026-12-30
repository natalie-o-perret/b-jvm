#include <exceptions.h>
#include <objects.h>

void raise_exception_object(vm_thread *thread, object obj) {
  DCHECK(!thread->current_exception && "Exception is already raised");
  DCHECK(obj && "Exception object must be non-null");

  thread->current_exception = obj;

#define T ((struct native_Throwable *)obj)

  stack_frame *frame = thread->stack.top;
  if (frame) {
    if (!is_frame_native(frame)) {
      T->faulting_insn = frame->program_counter;
      T->method = frame->method;
    }
  }
#undef T
}

// A second failure while reporting an exception must not replace the first
// one or recursively invoke the missing exception class.
int raise_vm_exception(vm_thread *thread, const slice exception_name, slice msg_utf8) {
  if (thread->current_exception)
    return -1;
  classdesc *type = bootstrap_lookup_class_impl(thread, exception_name, false);
  if (thread->current_exception)
    return -1;
  if (unlikely(!type || type->state != CD_STATE_INITIALIZED)) {
    if (!thread->vm->_cached_classdescs) {
      char diagnostic[320];
      snprintf(diagnostic, sizeof(diagnostic), "Cannot raise %.*s during bootstrap", fmt_slice(exception_name));
      thread->vm->startup_failed = true;
      vm_report_error(thread->vm, diagnostic);
      return -1;
    }
    type = cached_classes(thread->vm)->internal_error;
    msg_utf8 = exception_name;
  }

  object exception = new_object(thread, type);
  if (!exception)
    return -1;
  handle *root = make_handle(thread, exception);
  slice signature = msg_utf8.len ? STR("(Ljava/lang/String;)V") : STR("()V");
  cp_method *ctor = method_lookup(type, STR("<init>"), signature, false, false);
  if (ctor) {
    object msg = msg_utf8.len ? MakeJStringFromModifiedUTF8(thread, msg_utf8, false) : nullptr;
    if (!thread->current_exception)
      call_interpreter_synchronous(thread, ctor, (stack_value[]){{.obj = root->obj}, {.obj = msg}});
  }
  if (!thread->current_exception)
    raise_exception_object(thread, root->obj);
  drop_handle(thread, root);
  return 0;
}

int raise_vm_exception_no_msg(vm_thread *thread, const slice exception_name) {
  return raise_vm_exception(thread, exception_name, null_str());
}

void raise_div0_arithmetic_exception(vm_thread *thread) {
  raise_vm_exception(thread, STR("java/lang/ArithmeticException"), STR("/ by zero"));
}

void raise_unsatisfied_link_error(vm_thread *thread, const cp_method *method) {
  INIT_STACK_STRING(err, 1000);
  INIT_STACK_STRING(class_name, 1000);
  exchange_slashes_and_dots(&class_name, method->my_class->name);
  bprintf(err, "Method %.*s on class %.*s with descriptor %.*s", fmt_slice(method->name), fmt_slice(class_name),
          fmt_slice(method->unparsed_descriptor));
  raise_vm_exception(thread, STR("java/lang/UnsatisfiedLinkError"), err);
}

void raise_abstract_method_error(vm_thread *thread, const cp_method *method) {
  INIT_STACK_STRING(err, 1000);
  bprintf(err, "Found no concrete implementation of %.*s", fmt_slice(method->name));
  raise_vm_exception(thread, STR("java/lang/AbstractMethodError"), err);
}

void raise_negative_array_size_exception(vm_thread *thread, int count) {
  INIT_STACK_STRING(err, 12);
  bprintf(err, "%d", count);
  raise_vm_exception(thread, STR("java/lang/NegativeArraySizeException"), err);
}

void raise_null_pointer_exception(vm_thread *thread) {
  raise_vm_exception(thread, STR("java/lang/NullPointerException"), null_str());
}

void raise_verify_error(vm_thread *thread, slice message) {
  raise_vm_exception(thread, STR("java/lang/VerifyError"), message);
}

void raise_array_store_exception(vm_thread *thread, const slice class_name) {
  INIT_STACK_STRING(name, 1024);
  exchange_slashes_and_dots(&name, class_name);
  raise_vm_exception(thread, STR("java/lang/ArrayStoreException"), name);
}

void raise_incompatible_class_change_error(vm_thread *thread, const slice complaint) {
  raise_vm_exception(thread, STR("java/lang/IncompatibleClassChangeError"), complaint);
}

void raise_array_index_oob_exception(vm_thread *thread, int index, int length) {
  INIT_STACK_STRING(complaint, 80);
  bprintf(complaint, "Index %d out of bounds for array of length %d", index, length);
  raise_vm_exception(thread, STR("java/lang/ArrayIndexOutOfBoundsException"), complaint);
}

void raise_class_cast_exception(vm_thread *thread, const classdesc *from, const classdesc *to) {
  INIT_STACK_STRING(complaint, 1000);
  INIT_STACK_STRING(from_str, 1000);
  INIT_STACK_STRING(to_str, 1000);

  exchange_slashes_and_dots(&from_str, from->name);
  exchange_slashes_and_dots(&to_str, to->name);

  complaint = bprintf(complaint, "%.*s cannot be cast to %.*s", fmt_slice(from_str), fmt_slice(to_str));
  raise_vm_exception(thread, STR("java/lang/ClassCastException"), complaint);
}

void raise_illegal_monitor_state_exception(vm_thread *thread) {
  raise_vm_exception(thread, STR("java/lang/IllegalMonitorStateException"), null_str());
}
