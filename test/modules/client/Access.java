package client;

import java.util.function.Supplier;

// Each class has a separate constant pool. A failed symbolic reference must
// stay failed, but a fresh resolution should see updates to the module graph.
public class Access implements Supplier<Object> {
    public Object get() { return provider.Target.class; }

    public static class Array implements Supplier<Object> {
        public Object get() { return provider.Target[].class; }
    }

    public static class Method implements Supplier<Object> {
        public Object get() { return provider.Target.value(); }
    }

    public static class Lookup implements Supplier<Object> {
        public Object get() {
            try {
                return Class.forName("optional.Driver", false, getClass().getClassLoader());
            } catch (ClassNotFoundException expected) {
                return expected.getMessage();
            }
        }
    }

    public static class Child extends provider.Target {}
}
