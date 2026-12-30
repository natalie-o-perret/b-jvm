#include "cached_classdescs.h"
#include <natives-dsl.h>

#include <unistd.h>

// Read the constants in the bundled class files without triggering class
// initialisation during System.initPhase1. The JDK inlines the same values.
static cp_entry *property_constant(classdesc *owner, const char *name) {
  for (int i = 0; i < owner->fields_count; ++i) {
    cp_field *field = &owner->fields[i];
    if (!utf8_equals(field->name, name))
      continue;
    for (int j = 0; j < field->attributes_count; ++j) {
      attribute *attr = &field->attributes[j];
      if (attr->kind == ATTRIBUTE_KIND_CONSTANT_VALUE)
        return attr->constant_value;
    }
  }
  return nullptr;
}

static stack_value property_array(vm_thread *thread, slice *values, int length) {
  obj_header *array = CreateArray(thread, cached_classes(thread->vm)->string->array_type, (int[]){length}, 1);
  if (!array)
    return value_null();
  handle *props = make_handle(thread, array);
  for (int i = 0; i < length; ++i) {
    if (!values[i].chars)
      continue;
    obj_header *str = MakeJStringFromModifiedUTF8(thread, values[i], true);
    if (!str) {
      drop_handle(thread, props);
      return value_null();
    }
    ReferenceArrayStore(props->obj, i, str);
  }
  stack_value result = {.obj = props->obj};
  drop_handle(thread, props);
  return result;
}

DECLARE_NATIVE("jdk/internal/util", SystemProps_Raw, platformProperties, "()[Ljava/lang/String;") {
  char cwd[1024];
  CHECK(cwd == getcwd(cwd, sizeof(cwd)));

  // JDK 23 uses file.encoding at slot 4. JDK 27 replaces it with
  // native.encoding at 19 and adds stdin.encoding at 28.
  const struct {
    const char *field;
    const char *value;
  } defaults[] = {
      {"_display_country_NDX", "US"},
      {"_display_language_NDX", "en"},
      {"_display_script_NDX", ""},
      {"_display_variant_NDX", ""},
      {"_file_encoding_NDX", "UTF-8"},
      {"_file_separator_NDX", "/"},
      {"_format_country_NDX", "US"},
      {"_format_language_NDX", "en"},
      {"_format_script_NDX", ""},
      {"_format_variant_NDX", ""},
      {"_java_io_tmpdir_NDX", "/tmp"},
      {"_line_separator_NDX", "\n"},
      {"_native_encoding_NDX", "UTF-8"},
      {"_os_arch_NDX", "amd64"},
      {"_os_name_NDX", "Linux"},
      {"_os_version_NDX", "5.4.0"},
      {"_path_separator_NDX", ":"},
      {"_stderr_encoding_NDX", "UTF-8"},
      {"_stdin_encoding_NDX", "UTF-8"},
      {"_stdout_encoding_NDX", "UTF-8"},
      {"_sun_arch_data_model_NDX", sizeof(void *) == 4 ? "32" : "64"},
      {"_sun_cpu_endian_NDX", "little"},
      {"_sun_io_unicode_encoding_NDX", "UnicodeLittle"},
      {"_sun_jnu_encoding_NDX", "UTF-8"},
      {"_user_dir_NDX", cwd},
      {"_user_home_NDX", "/home/user"},
      {"_user_name_NDX", "user"},
  };
  classdesc *raw = thread->stack.top->method->my_class;
  cp_entry *size = property_constant(raw, "FIXED_LENGTH");
  slice values[64] = {};
  if (!size || size->kind != CP_KIND_INTEGER || size->number.ivalue <= 0 || size->number.ivalue > 64) {
    raise_incompatible_class_change_error(thread, STR("Invalid SystemProps.Raw.FIXED_LENGTH"));
    return value_null();
  }
  for (size_t i = 0; i < sizeof(defaults) / sizeof(*defaults); ++i) {
    cp_entry *index = property_constant(raw, defaults[i].field);
    if (!index)
      continue;
    if (index->kind != CP_KIND_INTEGER || index->number.ivalue < 0 || index->number.ivalue >= size->number.ivalue) {
      raise_incompatible_class_change_error(thread, str_to_utf8(defaults[i].field));
      return value_null();
    }
    values[index->number.ivalue] = str_to_utf8(defaults[i].value);
  }
  return property_array(thread, values, (int)size->number.ivalue);
}

DECLARE_NATIVE("jdk/internal/util", SystemProps_Raw, vmProperties, "()[Ljava/lang/String;") {
  char cwd[1024] = {0};
  CHECK(cwd == getcwd(cwd, sizeof(cwd)));
  INIT_STACK_STRING(java_home, 1040);
  // Preserve the historical mount name for both JDK images.
  java_home = bprintf(java_home, "%s/" BJVM_JAVA_HOME, strcmp(cwd, "/") == 0 ? "" : cwd);

  classdesc *version = bootstrap_lookup_class(thread, STR("java/lang/VersionProps"));
  if (!version)
    return value_null();
  cp_entry *spec = property_constant(version, "VERSION_SPECIFICATION");
  cp_entry *runtime = property_constant(version, "java_runtime_version");
  if (!spec || spec->kind != CP_KIND_STRING || !runtime || runtime->kind != CP_KIND_STRING) {
    raise_incompatible_class_change_error(thread, STR("Missing java.lang.VersionProps constants"));
    return value_null();
  }
  slice values[] = {
      STR("java.home"), java_home,
      STR("java.class.path"), hslc(thread->vm->application_classpath),
      STR("java.vm.name"), STR("Bovine JVM"),
      STR("java.vm.vendor"), STR("Bovine"),
      STR("java.vm.version"), runtime->string.chars,
      STR("java.vm.specification.name"), STR("Java Virtual Machine Specification"),
      STR("java.vm.specification.vendor"), STR("Oracle Corporation"),
      STR("java.vm.specification.version"), spec->string.chars,
  };
  return property_array(thread, values, sizeof(values) / sizeof(*values));
}
