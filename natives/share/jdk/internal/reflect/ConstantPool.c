#include "natives-dsl.h"

// JDK 27 removed the redundant constantPoolOop parameter. The index is
// the last argument on both layouts and the receiver owns the mirror.
#if BJVM_JDK_VERSION >= 27
#define CP_PARAMETERS "("
#else
#define CP_PARAMETERS "(Ljava/lang/Object;"
#endif

static cp_entry *lookup_entry(vm_thread *thread, obj_header *obj, int index, cp_kind expected) {
  struct native_ConstantPool *mirror = (void *)obj;
  classdesc *desc = mirror->reflected_class;
  constant_pool *pool = desc->pool;
  // init_constant_pool allocates an extra slot after constant_pool_count.
  if (!pool || index <= 0 || index >= pool->entries_len - 1) {
    raise_vm_exception(thread, STR("java/lang/IllegalArgumentException"), STR("Constant pool index out of bounds"));
    return nullptr;
  }
  cp_entry *entry = &pool->entries[index];
  if (entry->kind != expected) {
    raise_vm_exception(thread, STR("java/lang/IllegalArgumentException"), STR("Wrong constant pool entry type"));
    return nullptr;
  }
  return entry;
}

DECLARE_NATIVE("jdk/internal/reflect", ConstantPool, getSize0, CP_PARAMETERS ")I") {
  struct native_ConstantPool *mirror = (void *)obj->obj;
  constant_pool *pool = mirror->reflected_class->pool;
  return (stack_value){.i = pool ? pool->entries_len - 1 : 0};
}

DECLARE_NATIVE("jdk/internal/reflect", ConstantPool, getStringAt0, CP_PARAMETERS "I)Ljava/lang/String;") {
  cp_entry *entry = lookup_entry(thread, obj->obj, args[argc - 1].i, CP_KIND_STRING);
  if (!entry)
    return value_null();
  return (stack_value){.obj = MakeJStringFromModifiedUTF8(thread, entry->string.chars, true)};
}

DECLARE_NATIVE("jdk/internal/reflect", ConstantPool, getUTF8At0, CP_PARAMETERS "I)Ljava/lang/String;") {
  cp_entry *entry = lookup_entry(thread, obj->obj, args[argc - 1].i, CP_KIND_UTF8);
  if (!entry) {
    return (stack_value){.obj = nullptr};
  }
  return (stack_value){.obj = MakeJStringFromModifiedUTF8(thread, entry->utf8, true)};
}

DECLARE_NATIVE("jdk/internal/reflect", ConstantPool, getIntAt0, CP_PARAMETERS "I)I") {
  cp_entry *entry = lookup_entry(thread, obj->obj, args[argc - 1].i, CP_KIND_INTEGER);
  if (!entry) {
    return (stack_value){.obj = nullptr};
  }
  return (stack_value){.i = (int)entry->number.ivalue};
}

DECLARE_NATIVE("jdk/internal/reflect", ConstantPool, getDoubleAt0, CP_PARAMETERS "I)D") {
  cp_entry *entry = lookup_entry(thread, obj->obj, args[argc - 1].i, CP_KIND_DOUBLE);
  if (!entry) {
    return (stack_value){.obj = nullptr};
  }
  return (stack_value){.d = entry->number.dvalue};
}

DECLARE_NATIVE("jdk/internal/reflect", ConstantPool, getFloatAt0, CP_PARAMETERS "I)F") {
  cp_entry *entry = lookup_entry(thread, obj->obj, args[argc - 1].i, CP_KIND_FLOAT);
  if (!entry) {
    return (stack_value){.obj = nullptr};
  }
  return (stack_value){.f = (float)entry->number.dvalue};
}

DECLARE_NATIVE("jdk/internal/reflect", ConstantPool, getLongAt0, CP_PARAMETERS "I)J") {
  cp_entry *entry = lookup_entry(thread, obj->obj, args[argc - 1].i, CP_KIND_LONG);
  if (!entry) {
    return (stack_value){.obj = nullptr};
  }
  return (stack_value){.l = entry->number.ivalue};
}
