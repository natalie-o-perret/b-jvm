import java.io.DataInputStream;
import java.io.FileInputStream;
import java.io.IOException;
import java.lang.module.Configuration;
import java.lang.module.ModuleDescriptor;
import java.lang.module.ModuleFinder;
import java.lang.module.ModuleReader;
import java.lang.module.ModuleReference;
import java.util.List;
import java.util.Optional;
import java.util.Set;
import java.util.function.Supplier;

public class ModuleProbe {
    // The test classpath only contains ModuleProbe. Payloads are read as
    // resources, so each layer defines its own classes with the same names.
    static class Loader extends ClassLoader {
        private final String prefix;
        Loader(ClassLoader parent) { super(parent); prefix = parent == null ? "provider." : "client."; }

        @Override public Class<?> loadClass(String name) throws ClassNotFoundException {
            // Catch-type resolution can invoke this loader while an exception is in flight.
            if (name.equals("java.lang.ClassNotFoundException")) System.gc();
            return super.loadClass(name);
        }

        @Override protected Class<?> findClass(String name) throws ClassNotFoundException {
            if (!name.startsWith(prefix)) throw new ClassNotFoundException(name);
            String path = "payload/" + name.replace('.', '/') + ".class";
            try (var in = new DataInputStream(new FileInputStream(path))) {
                byte[] bytes = in.readAllBytes();
                return defineClass(name, bytes, 0, bytes.length);
            } catch (IOException e) {
                throw new ClassNotFoundException(name, e);
            }
        }
    }

    static ModuleLayer.Controller layer(ModuleDescriptor descriptor, ModuleLayer parent, Loader loader) {
        ModuleReference ref = new ModuleReference(descriptor, null) {
            public ModuleReader open() { throw new UnsupportedOperationException(); }
        };
        ModuleFinder finder = new ModuleFinder() {
            public Optional<ModuleReference> find(String name) {
                return descriptor.name().equals(name) ? Optional.of(ref) : Optional.empty();
            }
            public Set<ModuleReference> findAll() { return Set.of(ref); }
        };
        Configuration config = parent.configuration().resolve(finder, ModuleFinder.of(), Set.of(descriptor.name()));
        return ModuleLayer.defineModules(config, List.of(parent), name -> loader);
    }

    static Supplier<?> probe(Loader loader, String suffix) throws Exception {
        return (Supplier<?>) loader.loadClass("client.Access" + suffix).getConstructor().newInstance();
    }

    static void denied(Supplier<?> probe) {
        try {
            probe.get();
            throw new AssertionError("Expected IllegalAccessError from " + probe.getClass());
        } catch (IllegalAccessError expected) {}
    }

    static void check(boolean ok) {
        if (!ok) throw new AssertionError("Wrong result in module probe");
    }

    public static boolean run() throws Exception {
        // The base-only 23 fixture ships logging in the runtime JAR. Logging
        // needs ClassLoaderValue, but our application still cannot link it.
        if (Runtime.version().feature() == 23 || ModuleLayer.boot().findModule("java.logging").isPresent())
            check(java.util.logging.Level.INFO.intValue() == 800);
        check(!ModuleProbe.class.getModule().isNamed());
        try {
            throw new AssertionError("Unexpected access to " + jdk.internal.loader.ClassLoaderValue.class);
        } catch (IllegalAccessError expected) {}

        Module sql = ModuleLayer.boot().findModule("java.sql").orElse(null);
        if (sql != null) {
            Class<?> date = Class.forName(sql, "java.sql.Date");
            check(date != null && date.getModule() == sql && date.getClassLoader() == sql.getClassLoader());
            check(Class.forName(sql, "java.lang.String") == null);
        }
        Loader host = new Loader(null);
        var provider = layer(ModuleDescriptor.newModule("m.provider").packages(Set.of("provider")).build(),
                             ModuleLayer.boot(), host);
        Module target = provider.layer().findModule("m.provider").orElseThrow();
        Class<?> type = host.loadClass("provider.Target");
        check(type.getModule() == target);

        Loader first = new Loader(host);
        Loader second = new Loader(host);
        ModuleDescriptor consumer = ModuleDescriptor.newModule("m.client").exports("client").build();
        var a = layer(consumer, provider.layer(), first);
        var b = layer(consumer, provider.layer(), second);
        Module left = a.layer().findModule("m.client").orElseThrow();
        Module right = b.layer().findModule("m.client").orElseThrow();
        check(left != right);
        Supplier<?> before = probe(first, "");
        check(before.getClass().getModule() == left);
        check(!left.canRead(target));
        Supplier<?> lookup = probe(first, "$Lookup");
        check("optional.Driver".equals(lookup.get()));
        check("optional.Driver".equals(lookup.get())); // cached catch type

        // A qualified export alone is not enough. Superclass resolution has
        // to use the class being defined, not the current ClassLoader frame.
        provider.addExports(target, "provider", left);
        denied(before);
        try {
            first.loadClass("client.Access$Child");
            throw new AssertionError("Missing superclass access check");
        } catch (IllegalAccessError expected) {}
        a.addReads(left, target);
        System.gc();
        denied(before);
        check(probe(first, "$Method").get().equals(42));
        check(((Class<?>) probe(first, "$Array").get()).getModule() == target);

        // A second layer has the same module name, but no export to it.
        b.addReads(right, target);
        check(!target.isExported("provider", right));
        denied(probe(second, ""));
        denied(probe(second, "$Array"));
        provider.addExports(target, "provider", right);
        check(probe(second, "$Method").get().equals(42));
        check(second.loadClass("client.Access$Child").getSuperclass() == type);

        // An automatic module reads every unnamed module, including a
        // loader that hasn't defined any classes at layer creation time.
        Loader unnamed = new Loader(null);
        Loader automatic = new Loader(unnamed);
        layer(ModuleDescriptor.newAutomaticModule("m.auto").packages(Set.of("client")).build(),
              ModuleLayer.boot(), automatic);
        check(probe(automatic, "$Method").get().equals(42));

        // Ordinary named modules need an explicit read edge, even when
        // the class can be resolved via parent delegation.
        Loader reader = new Loader(unnamed);
        var c = layer(consumer, ModuleLayer.boot(), reader);
        denied(probe(reader, ""));
        c.addReads(c.layer().findModule("m.client").orElseThrow(), unnamed.getUnnamedModule());
        check(probe(reader, "$Method").get().equals(42));

        // Reusing a loader for a conflicting layer must leave its existing
        // package binding untouched.
        try {
            layer(ModuleDescriptor.newModule("m.other").packages(Set.of("client")).build(),
                  ModuleLayer.boot(), reader);
            throw new AssertionError("Package conflict accepted");
        } catch (LayerInstantiationException expected) {}
        check(probe(reader, "$Array").getClass().getModule() == c.layer().findModule("m.client").orElseThrow());
        // Revisit a cached constructor after several compactions. A single
        // method/constructor mirror slot must only be relocated once.
        System.gc();
        System.gc();
        check(probe(first, "").getClass() == before.getClass());
        check(probe(first, "$Method").get().equals(42));
        return true;
    }

    public static void main(String[] args) throws Exception { System.out.println(run()); }
}
