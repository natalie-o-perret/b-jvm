#include "objects.h"
#include "arrays.h"
#include "exceptions.h"

#include <natives-dsl.h>

/**
*Module module,
boolean isOpen,
String version,
String location,
Object[] pns
*/
DECLARE_NATIVE("java/lang", Module, defineModule0,
               "(Ljava/lang/Module;ZLjava/lang/String;Ljava/lang/String;[Ljava/lang/Object;)V") {
  DCHECK(argc == 5);

  obj_header *name = LoadFieldObject(args[0].handle->obj, "java/lang/String", "name");
  heap_string s;
  if (read_string_to_utf8(thread, &s, name)) {
    return value_null(); // oom
  }

  object loader = LoadFieldObject(args[0].handle->obj, "java/lang/ClassLoader", "loader");
  classloader *cl = is_image_loader(loader) ? thread->vm->bootstrap_classloader
                                          : unmirror_classloader(thread->vm, loader);
  if (hash_table_lookup(&cl->modules, s.chars, s.len)) {
    raise_vm_exception(thread, STR("java/lang/IllegalStateException"), hslc(s));
    free_heap_str(s);
    return value_null();
  }
  module *owner = define_module(thread->vm, cl, hslc(s), args[0].handle->obj);
  free_heap_str(s);

  // The runtime image is a flat classpath, so recover boot package ownership
  // from the JDK rather than guessing it from the first path segment.
  obj_header *packages = args[4].handle->obj;
  if (packages) {
    for (int i = 0; i < ArrayLength(packages); ++i) {
      heap_string package;
      if (read_string_to_utf8(thread, &package, ReferenceArrayLoad(packages, i)))
        return value_null();
      for (u32 j = 0; j < package.len; ++j)
        if (package.chars[j] == '.')
          package.chars[j] = '/';
      (void)hash_table_insert(&cl->module_packages, package.chars, package.len, owner);
      free_heap_str(package);
    }
    bind_module_packages(cl);
  }

  return value_null();
}

DECLARE_NATIVE("java/lang", Module, addReads0, "(Ljava/lang/Module;Ljava/lang/Module;)V") {
  DCHECK(argc == 2);
  return value_null();
}

DECLARE_NATIVE("java/lang", Module, addExportsToAll0, "(Ljava/lang/Module;Ljava/lang/String;)V") {
  DCHECK(argc == 2);
  return value_null();
}

DECLARE_NATIVE("java/lang", Module, addExports0, "(Ljava/lang/Module;Ljava/lang/String;Ljava/lang/Module;)V") {
  DCHECK(argc == 3);
  return value_null();
}