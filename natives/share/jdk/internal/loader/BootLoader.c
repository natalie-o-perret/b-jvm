
// setBootLoaderUnnamedModule0

#include <natives-dsl.h>

DECLARE_NATIVE("jdk/internal/loader", BootLoader, setBootLoaderUnnamedModule0, "(Ljava/lang/Module;)V") {
  classloader *cl = thread->vm->bootstrap_classloader;
  module *unnamed = hash_table_lookup(&cl->modules, "<unnamed>", -1);
  if (unnamed)
    unnamed->reflection_object = args[0].handle->obj;
  else
    define_module(thread->vm, cl, STR("<unnamed>"), args[0].handle->obj);
  return value_null();
}

DECLARE_NATIVE("jdk/internal/loader", BootLoader, getSystemPackageLocation, "(Ljava/lang/String;)Ljava/lang/String;") {
  return value_null(); // TODO
}
