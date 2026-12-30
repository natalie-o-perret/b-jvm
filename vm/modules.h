//
// Created by alec on 1/13/25.
//

#ifndef MODULES_H
#define MODULES_H

#include "bjvm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { EXPORT_TO_MODULE, EXPORT_EVERYONE, EXPORT_ALL_UNNAMED } export_scope;

void free_module(void *entry);
module *module_for_mirror(vm_thread *thread, object mirror);
void module_add_reads(module *from, module *to);
void module_add_exports(module *from, slice package, export_scope scope, module *to);
slice class_package(slice name);
int check_class_access(vm_thread *thread, classdesc *caller, classdesc *target);

typedef enum {
  MODULE_NORMAL,
  MODULE_OPEN,
} module_kind;

typedef enum { MODULEPATH_ENTRY_DEFINITION, MODULEPATH_ENTRY_DIRECTORY } modulepath_entry_kind;

typedef struct {
  module_kind kind;
} module_definition;

typedef struct {
  heap_string path;
  module_definition *module_definitions;
  size_t module_count;
} module_directory;

typedef struct {
  modulepath_entry_kind kind;
  union {
    module_definition *module;
    module_directory *directory;
  };
} modulepath_entry;

typedef struct {
  modulepath_entry *entries;
  int entries_len;
  int entries_cap;

  heap_string as_colon_separated;
} modulepath;

#ifdef __cplusplus
}
#endif

#endif // MODULES_H
