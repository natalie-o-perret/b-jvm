#include "classfile.h"
#include "classpath.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

struct class_def {
  char *name;
  int imp_padding;
  char *fields;
};

void print_field(const cp_field *field) {
  if ((field->access_flags & ACCESS_STATIC))
    return;
  const char *name;
  switch (field->parsed_descriptor.repr_kind) {
  case TYPE_KIND_FLOAT:
    name = "float ";
    break;
  case TYPE_KIND_DOUBLE:
    name = "double ";
    break;
  case TYPE_KIND_INT:
    name = "s32 ";
    break;
  case TYPE_KIND_LONG:
    name = "s64 ";
    break;
  case TYPE_KIND_REFERENCE:
    name = "obj_header *";
    break;
  case TYPE_KIND_BOOLEAN:
    name = "_Alignas(4) bool ";
    break;
  case TYPE_KIND_CHAR:
    name = "_Alignas(4) u16 ";
    break;
  case TYPE_KIND_BYTE:
    name = "_Alignas(4) s8 ";
    break;
  case TYPE_KIND_SHORT:
    name = "_Alignas(4) s16 ";
    break;
  default:
  case TYPE_KIND_VOID:
    UNREACHABLE();
  }
  printf("  %s%.*s;  // %.*s\n", name, fmt_slice(field->name),
         fmt_slice(field->descriptor));
}

// Read layouts without booting the VM. Boot itself requires native structs
// matching the target JDK. Superclass fields precede the VM-specific padding.
static int print_fields(classpath *cp, slice name, const char *padding, int depth) {
  if (name.len > MAX_CF_NAME_LENGTH || depth > 32) {
    fprintf(stderr, "Invalid class hierarchy at %.*s\n", fmt_slice(name));
    return 1;
  }
  INIT_STACK_STRING(path, MAX_CF_NAME_LENGTH + 6);
  slice file = bprintf(path, "%.*s.class", fmt_slice(name));
  u8 *bytes;
  size_t size;
  if (lookup_classpath(cp, file, &bytes, &size)) {
    fprintf(stderr, "Cannot find %.*s\n", fmt_slice(file));
    return 1;
  }
  classdesc desc = {0};
  heap_string error = {0};
  int failed = parse_classfile(bytes, size, &desc, &error);
  free(bytes);
  if (failed) {
    fprintf(stderr, "Cannot parse %.*s: %s\n", fmt_slice(file), error.chars);
    free_heap_str(error);
    return 1;
  }
  if (desc.super_class && !utf8_equals(desc.super_class->name, "java/lang/Object")) {
    if (!depth)
      printf("  // superclass fields\n");
    failed = print_fields(cp, desc.super_class->name, nullptr, depth + 1);
  }
  if (!failed) {
    if (padding && *padding)
      printf("  // implementation-dependent fields\n%s", padding);
    if (!depth)
      printf("  // my fields\n");
    for (int j = 0; j < desc.fields_count; ++j)
      print_field(&desc.fields[j]);
  }
  arena_uninit(&desc.arena);
  return failed;
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "Usage: %s <natives.txt> <boot classpath>\n", argv[0]);
    return 1;
  }

  // Compare each runtime's output to its BJVM_JDK_VERSION branch in natives_gen.h.
  classpath cp = {0};
  char *error = init_classpath(&cp, str_to_utf8(argv[2]));
  if (error) {
    fprintf(stderr, "%s\n", error);
    free(error);
    return 1;
  }

  // Read natives.txt line by line
  FILE *f = fopen(argv[1], "r");
  if (!f) {
    fprintf(stderr, "Failed to open %s\n", argv[1]);
    return 1;
  }

  char *lines[100];
  size_t line_count = 0;

  struct class_def classes[100];
  int class_count = 0;

  while (!feof(f)) {
    char *line = nullptr;
    size_t len = 0;
    ssize_t read = getline(&line, &len, f);
    if (read == -1) {
      break;
    }
    DCHECK(line_count < 100);
    lines[line_count++] = line;
  }

  // Packing rules: all ints/boolean become int, float/double/long stays,
  // reference types are pointers

  for (size_t i = 0; i < line_count; ++i) {
    char *line = lines[i];
    if (!isspace(line[0])) { // class name
      int padding = 0;
      char fields[1024] = {0};
      size_t j = i + 1;
      for (; j < line_count; ++j) {
        char *line = lines[j];
        if (isspace(line[0])) {
          padding += 1;
          strcat(fields, line);
          strcat(fields, "\n");
        } else {
          break;
        }
      }
      line[strcspn(line, "\r\n")] = '\0';
      classes[class_count++] =
          (struct class_def){line, padding, strdup(fields)};
      i = j - 1;
    }
  }

  printf("/** BEGIN CODEGEN SECTION (gen_natives.c) */\n");

  for (int i = 0; i < class_count; ++i) {
    char *last_slash = strrchr(classes[i].name, '/');
    char *simple_name = last_slash ? last_slash + 1 : classes[i].name;
    printf("struct native_%s {\n", simple_name);
    printf("  obj_header base;\n");
    if (print_fields(&cp, str_to_utf8(classes[i].name), classes[i].fields, 0))
      return 1;
    printf("};\n");
  }

  free_classpath(&cp);
  printf("static inline void register_native_padding(vm *vm) {\n");

  for (int i = 0; i < class_count; ++i) {
    printf("  (void)hash_table_insert(&vm->class_padding, \"%s\", -1, "
           "(void*) (%d * sizeof(void*)));\n",
           classes[i].name, classes[i].imp_padding);
  }

  printf("}\n");
  printf("/** END CODEGEN SECTION (gen_natives.c) */\n");
}
