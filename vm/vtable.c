#include "vtable.h"
#include "bjvm.h"
#include "classfile.h"

static bool same_runtime_package(const classdesc *a, const classdesc *b) {
  // Find last slash in both names, and compare the strings up to that point.
  const char *as = strrchr(a->name.chars, '/');
  const char *bs = strrchr(b->name.chars, '/');
  if (as == nullptr || bs == nullptr)
    // both are in the root package
    return as == bs;
  ptrdiff_t a_count = as - a->name.chars, b_count = bs - b->name.chars;
  return a_count == b_count && memcmp(a->name.chars, b->name.chars, a_count) == 0;
}

// The overrides relation is transitive, so we build it up during vtable
// creation.
static bool method_overrides(const cp_method *overrides, const cp_method *overridden) {
  if (overrides == nullptr)
    return false;
  // See JVMS 5.4.5: Criteria are that the overriding method is not private,
  // and the method is either public or protected, or package-private and in
  // the same run-time package as the overridden method.
  if (overrides->access_flags & ACCESS_PRIVATE)
    return false;
  if (0 == (overrides->access_flags & (ACCESS_PROTECTED | ACCESS_PUBLIC)))
    return same_runtime_package(overrides->my_class, overridden->my_class);
  return true;
}

static bool vtable_include(const cp_method *method) {
  return !method->is_ctor && !method->is_clinit && !(method->access_flags & ACCESS_STATIC) && !method->overrides;
}

static itable_method_t mark_ambiguous(itable_method_t m) {
  return m | ITABLE_METHOD_BIT_INVALID | ITABLE_METHOD_BIT_AMBIGUOUS;
}

static itable_method_t make(const cp_method *m) {
  itable_method_t v = (itable_method_t)m;
  if (m->access_flags & ACCESS_ABSTRACT) {
    v |= ITABLE_METHOD_BIT_INVALID;
  }
  return v;
}

static bool itable_include(const cp_method *method) {
  return !method->is_ctor && !method->is_clinit && !(method->access_flags & ACCESS_STATIC);
}

// JVMS 5.4.6: a class implementation takes precedence. Otherwise choose the
// sole concrete maximally specific interface method. An abstract redeclaration
// in a subinterface also suppresses its parent's default.
static itable_method_t select_interface_method(classdesc *cd, cp_method *declaration) {
  if (declaration->access_flags & ACCESS_PRIVATE)
    return make(declaration);
  slice name = declaration->name;
  slice descriptor = declaration->unparsed_descriptor;
  cp_method *impl = method_lookup(cd, name, descriptor, true, false);
  if (impl && !(impl->access_flags & ACCESS_STATIC) && method_overrides(impl, declaration))
    return make(impl);

  cp_method *selected = nullptr;
  for (int i = 0; i < arrlen(cd->itables.interfaces); ++i) {
    classdesc *owner = cd->itables.interfaces[i];
    cp_method *candidate = method_lookup(owner, name, descriptor, false, false);
    if (!candidate || candidate->access_flags & (ACCESS_STATIC | ACCESS_PRIVATE | ACCESS_ABSTRACT))
      continue;

    bool overridden = false;
    for (int j = 0; j < arrlen(cd->itables.interfaces); ++j) {
      classdesc *sub = cd->itables.interfaces[j];
      if (sub == owner || !instanceof(sub, owner))
        continue;
      cp_method *replacement = method_lookup(sub, name, descriptor, false, false);
      if (replacement && !(replacement->access_flags & (ACCESS_STATIC | ACCESS_PRIVATE))) {
        overridden = true;
        break;
      }
    }
    if (overridden)
      continue;
    if (selected)
      return mark_ambiguous(make(selected));
    selected = candidate;
  }
  return selected ? make(selected) : make(declaration) | ITABLE_METHOD_BIT_INVALID;
}

static void setup_itables(classdesc *super, classdesc *cd) {
  itables *tables = &cd->itables;
  DCHECK(!tables->interfaces, "i-tables already set up");

  // Gather the transitive closure first. A more specific interface may arrive
  // through a different parent or through the superclass, in either order.
  for (int i = 0; i <= cd->interfaces_count; ++i) {
    classdesc *parent = i < cd->interfaces_count ? cd->interfaces[i]->classdesc : super;
    for (int j = 0; j < arrlen(parent->itables.interfaces); ++j) {
      classdesc *iface = parent->itables.interfaces[j];
      if (!instanceof(cd, iface))
        arrput(tables->interfaces, iface);
    }
  }

  for (int i = 0; i < arrlen(tables->interfaces); ++i) {
    classdesc *iface = tables->interfaces[i];
    itable table = {iface};
    for (int j = 0; j < iface->methods_count; ++j) {
      cp_method *declaration = iface->methods + j;
      if (itable_include(declaration)) {
        DCHECK(declaration->itable_index == arrlenu(table.methods));
        arrput(table.methods, select_interface_method(cd, declaration));
      }
    }
    arrput(tables->entries, table);
  }
}

// TODO consider optimizing final methods out of the tables?
void set_up_function_tables(classdesc *cd) {
  vtable *vtable = &cd->vtable;
  DCHECK(!vtable->methods, "v-table already set up");

  // If the class has a superclass, copy its vtable, replacing methods which
  // are overridden.
  if (cd->super_class) {
    classdesc *super = cd->super_class->classdesc;
    for (size_t i = 0; i < arrlenu(super->vtable.methods); ++i) {
      cp_method *method = super->vtable.methods[i];
      cp_method *replacement = method_lookup(cd, method->name, method->unparsed_descriptor, false, false);
      if (method_overrides(replacement, method)) {
        replacement->vtable_index = method->vtable_index;
        DCHECK(method->vtable_index == i);
        method = replacement;
        replacement->overrides = true;
      }
      arrpush(vtable->methods, method);
    }

    setup_itables(super, cd);
  }

  // If the class is itself an interface, create a new itable representing that
  // interface, only including the appropriate functions (i.e., functions which
  // are public and non-static).
  if (cd->access_flags & ACCESS_INTERFACE) {
    itable itable = {cd};
    for (int i = 0; i < cd->methods_count; ++i) {
      cp_method *method = cd->methods + i;
      if (itable_include(method)) {
        method->itable_index = arrlen(itable.methods);
        arrpush(itable.methods, make(method));
      }
    }
    itables *itables = &cd->itables;
    arrput(itables->interfaces, cd);
    arrput(itables->entries, itable);
  }

  // Then push all new methods which are not represented in a vtable into the
  // class's vtable
  for (int i = 0; i < cd->methods_count; ++i) {
    cp_method *method = cd->methods + i;
    if (vtable_include(method)) {
      method->vtable_index = arrlenu(vtable->methods);
      arrpush(vtable->methods, method);
    }
  }
}

void free_function_tables(classdesc *classdesc) {
  arrfree(classdesc->vtable.methods);
  for (int i = 0; i < arrlen(classdesc->itables.entries); ++i) {
    arrfree(classdesc->itables.entries[i].methods);
  }
  arrfree(classdesc->itables.interfaces);
  arrfree(classdesc->itables.entries);
}

cp_method *vtable_lookup(classdesc const *classdesc, size_t index) {
  DCHECK(index < arrlenu(classdesc->vtable.methods) && "vtable index out of range");
  return classdesc->vtable.methods[index];
}

cp_method *itable_lookup(classdesc const *cd, classdesc const *interface, size_t index) {
  for (int i = 0; i < arrlen(cd->itables.interfaces); ++i) {
    if (cd->itables.interfaces[i] == interface) {
      itable itable = cd->itables.entries[i];
      DCHECK(index < arrlenu(itable.methods) && "itable index out of range");
      itable_method_t m = itable.methods[index];
      if (m & ITABLE_METHOD_BIT_INVALID) {
        return nullptr;
      }
      cp_method *method = (cp_method *)m;
      return method;
    }
  }
  return nullptr;
}