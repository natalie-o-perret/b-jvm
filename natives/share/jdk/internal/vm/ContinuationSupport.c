#include <natives-dsl.h>

// Bovine schedules interpreter frames cooperatively. It cannot mount
// java.lang.VirtualThread continuation stacks on carrier threads.
DECLARE_NATIVE("jdk/internal/vm", ContinuationSupport, isSupported0, "()Z") {
  return (stack_value){.i = false};
}
