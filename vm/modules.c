#include "modules.h"
#include "exceptions.h"
#include "objects.h"

typedef struct {
  bool everyone, all_unnamed;
  module **targets;
} package_exports;

static void free_exports(void *entry) {
  package_exports *exports = entry;
  arrfree(exports->targets);
  free(exports);
}

void free_module(void *entry) {
  module *mod = entry;
  arrfree(mod->reads);
  if (mod->exports.entries)
    free_hash_table(mod->exports);
  free(mod);
}

// Resolve by mirror identity. Names alone cannot distinguish modules in two
// layers, including distinct unnamed modules with the same parent loader.
module *module_for_mirror(vm_thread *thread, object mirror) {
  vm *vm = thread->vm;
  for (int i = 0; i < arrlen(vm->active_classloaders); ++i) {
    hash_table_iterator it = hash_table_get_iterator(&vm->active_classloaders[i]->modules);
    module *mod;
    while (hash_table_iterator_has_next(it, nullptr, nullptr, (void **)&mod)) {
      if (mod->reflection_object == mirror)
        return mod;
      hash_table_iterator_next(&it);
    }
  }
  // An edge can target an unnamed module before its loader defines a class.
  if (!LoadFieldObject(mirror, "java/lang/String", "name")) {
    object loader = LoadFieldObject(mirror, "java/lang/ClassLoader", "loader");
    classloader *cl = unmirror_classloader(vm, loader);
    if (!hash_table_contains(&cl->modules, "<unnamed>", -1))
      return define_module(vm, cl, STR("<unnamed>"), mirror);
  }
  raise_vm_exception(thread, STR("java/lang/IllegalArgumentException"), STR("Unknown module"));
  return nullptr;
}

static bool contains_target(module **targets, module *other) {
  for (int i = 0; i < arrlen(targets); ++i)
    if (targets[i] == other)
      return true;
  return false;
}

void module_add_reads(module *from, module *to) {
  if (!to)
    from->reads_all_unnamed = true;
  else if (!contains_target(from->reads, to))
    arrput(from->reads, to);
}

void module_add_exports(module *from, slice package, export_scope scope, module *to) {
  if (!from->exports.entries)
    from->exports = make_hash_table(free_exports, 0.75, 4);
  package_exports *rule = hash_table_lookup(&from->exports, package.chars, package.len);
  if (!rule) {
    rule = calloc(1, sizeof(*rule));
    (void)hash_table_insert(&from->exports, package.chars, package.len, rule);
  }
  if (scope == EXPORT_EVERYONE)
    rule->everyone = true;
  else if (scope == EXPORT_ALL_UNNAMED)
    rule->all_unnamed = true;
  else if (!contains_target(rule->targets, to))
    arrput(rule->targets, to);
}

static bool exports_to(module *owner, slice package, module *to) {
  if (!owner->named || owner->open)
    return true;
  if (!owner->exports.entries)
    return false;
  package_exports *rule = hash_table_lookup(&owner->exports, package.chars, package.len);
  return rule && (rule->everyone || (rule->all_unnamed && !to->named) || contains_target(rule->targets, to));
}

slice class_package(slice name) {
  u32 end = name.len;
  while (end && name.chars[end - 1] != '/')
    --end;
  return (slice){.chars = name.chars, .len = end ? end - 1 : 0};
}

// JVMS 5.4.4. Array accessibility follows the ultimate component, while
// non-public classes require the same package name AND defining loader.
int check_class_access(vm_thread *thread, classdesc *caller, classdesc *target) {
  if (!thread->vm->module_system_ready || !caller)
    return 0;
  if (target->dimensions)
    target = target->base_component;
  if (!target || target->kind == CD_KIND_PRIMITIVE || caller == target)
    return 0;

  module *from = caller->module;
  module *to = target->module;
  slice package = class_package(target->name);
  const char *why;
  if (!(target->access_flags & ACCESS_PUBLIC)) {
    // Module identity already includes the defining loader. A hidden class
    // defined by an image loader can reference a host in the flat archive.
    if (from && from == to && utf8_equals_utf8(class_package(caller->name), package))
      return 0;
    why = "different runtime package";
  } else if (!from || !to) {
    why = "module not registered";
  } else if (from == to) {
    return 0;
#if BJVM_JDK_VERSION == 23
  } else if (caller->legacy_image_base == to) {
    // Missing descriptors in the base-only fixture also remove the JDK's
    // qualified exports. This edge applies to the actual image class only.
    return 0;
#endif
  } else if (from->named && !(from->reads_all_unnamed && !to->named) && !contains_target(from->reads, to)) {
    why = "module does not read target module";
  } else if (!exports_to(to, package, from)) {
    why = "package not exported to caller";
  } else {
    return 0;
  }
  INIT_STACK_STRING(message, 1024);
  message = bprintf(message, "%.*s cannot access %.*s (%s)", fmt_slice(caller->name), fmt_slice(target->name), why);
  if (message.len > 1024)
    message.len = 1024;
  raise_vm_exception(thread, STR("java/lang/IllegalAccessError"), message);
  return -1;
}
