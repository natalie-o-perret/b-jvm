#include "objects.h"
#include "arrays.h"
#include "exceptions.h"
#include "modules.h"

#include <natives-dsl.h>

static int read_package(vm_thread *thread, object name, heap_string *result) {
  if (read_string_to_utf8(thread, result, name))
    return -1;
  for (u32 j = 0; j < result->len; ++j)
    if (result->chars[j] == '.')
      result->chars[j] = '/';
  return 0;
}

static bool package_in_use(classloader *cl, slice package) {
  if (hash_table_contains(&cl->module_packages, package.chars, package.len))
    return true;
  hash_table_iterator it = hash_table_get_iterator(&cl->loaded);
  classdesc *cd;
  while (hash_table_iterator_has_next(it, nullptr, nullptr, (void **)&cd)) {
    if (utf8_equals_utf8(class_package(cd->name), package))
      return true;
    hash_table_iterator_next(&it);
  }
  return false;
}

DECLARE_NATIVE("java/lang", Module, defineModule0,
               "(Ljava/lang/Module;ZLjava/lang/String;Ljava/lang/String;[Ljava/lang/Object;)V") {
  DCHECK(argc == 5);
  object name = LoadFieldObject(args[0].handle->obj, "java/lang/String", "name");
  heap_string s;
  if (read_string_to_utf8(thread, &s, name))
    return value_null();

  // Only the boot layer shares the flat runtime image. A custom layer
  // always uses its defining loader, even if it is the system loader.
  object loader = LoadFieldObject(args[0].handle->obj, "java/lang/ClassLoader", "loader");
  bool boot = !thread->vm->module_system_ready && is_image_loader(loader);
  classloader *cl = boot ? thread->vm->bootstrap_classloader : unmirror_classloader(thread->vm, loader);
  if (hash_table_contains(&cl->modules, s.chars, s.len)) {
    raise_vm_exception(thread, STR("java/lang/IllegalStateException"), hslc(s));
    free_heap_str(s);
    return value_null();
  }

  // Check every package before publishing the descriptor. In particular,
  // defining a second layer must not steal an existing loader's packages.
  int count = args[4].handle->obj ? ArrayLength(args[4].handle->obj) : 0;
  heap_string *packages = count ? calloc(count, sizeof(heap_string)) : nullptr;
  if (count && !packages) {
    free_heap_str(s);
    out_of_memory(thread);
    return value_null();
  }
  for (int i = 0; i < count; ++i) {
    if (read_package(thread, ReferenceArrayLoad(args[4].handle->obj, i), &packages[i]))
      goto done;
    if (!boot && package_in_use(cl, hslc(packages[i]))) {
      raise_vm_exception(thread, STR("java/lang/IllegalStateException"), hslc(packages[i]));
      goto done;
    }
  }

  module *owner = define_module(thread->vm, cl, hslc(s), args[0].handle->obj);
  owner->open = args[1].i != 0; // includes automatic modules
  for (int i = 0; i < count; ++i)
    (void)hash_table_insert(&cl->module_packages, packages[i].chars, packages[i].len, owner);
  if (boot)
    bind_module_packages(cl);

done:
  for (int i = 0; i < count; ++i)
    free_heap_str(packages[i]);
  free(packages);
  free_heap_str(s);
  return value_null();
}

DECLARE_NATIVE("java/lang", Module, addReads0, "(Ljava/lang/Module;Ljava/lang/Module;)V") {
  DCHECK(argc == 2);
  module *from = module_for_mirror(thread, args[0].handle->obj);
  if (!from)
    return value_null();
  // JDK Module.implAddReads uses null to represent ALL-UNNAMED.
  object target = args[1].handle->obj;
  module *to = target ? module_for_mirror(thread, target) : nullptr;
  if (!target || to)
    module_add_reads(from, to);
  return value_null();
}

static stack_value add_export(vm_thread *thread, value *args, export_scope scope) {
  module *from = module_for_mirror(thread, args[0].handle->obj);
  if (!from)
    return value_null();
  module *to = nullptr;
  if (scope == EXPORT_TO_MODULE) {
    to = module_for_mirror(thread, args[2].handle->obj);
    if (!to)
      return value_null();
  }
  heap_string package;
  if (read_package(thread, args[1].handle->obj, &package))
    return value_null();
  module_add_exports(from, hslc(package), scope, to);
  free_heap_str(package);
  return value_null();
}

DECLARE_NATIVE("java/lang", Module, addExportsToAll0, "(Ljava/lang/Module;Ljava/lang/String;)V") {
  DCHECK(argc == 2);
  return add_export(thread, args, EXPORT_EVERYONE);
}

DECLARE_NATIVE("java/lang", Module, addExportsToAllUnnamed0, "(Ljava/lang/Module;Ljava/lang/String;)V") {
  DCHECK(argc == 2);
  return add_export(thread, args, EXPORT_ALL_UNNAMED);
}

DECLARE_NATIVE("java/lang", Module, addExports0, "(Ljava/lang/Module;Ljava/lang/String;Ljava/lang/Module;)V") {
  DCHECK(argc == 3);
  return add_export(thread, args, EXPORT_TO_MODULE);
}
