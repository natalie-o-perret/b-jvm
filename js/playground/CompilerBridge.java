import java.io.*;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.util.*;
import javax.tools.*;
import static javax.tools.StandardLocation.*;
import static javax.tools.JavaFileObject.Kind.*;

// The source and generated classes stay in memory. Resolve platform types
// through java.base's runtime image instead of opening the host JDK.
public final class CompilerBridge extends ForwardingJavaFileManager<JavaFileManager> {
    private static final Location BASE = StandardLocation.locationFor("SYSTEM_MODULES[java.base]");
    private final Map<String, List<JavaFileObject>> packages = new HashMap<>();
    private final Map<String, ByteArrayOutputStream> code = new HashMap<>();

    private static class TypeFile extends SimpleJavaFileObject {
        final String name;

        TypeFile(String name) {
            super(URI.create("jrt:/" + name.replace('.', '/') + ".class"), CLASS);
            this.name = name;
        }

        public InputStream openInputStream() throws IOException {
            InputStream in = Object.class.getResourceAsStream(getName());
            if (in == null) throw new IOException(getName());
            return in;
        }
    }

    private CompilerBridge(JavaFileManager manager, String index) {
        super(manager);
        for (String name : index.split("\n")) {
            String pkg = name.substring(0, name.lastIndexOf('.'));
            packages.computeIfAbsent(pkg, k -> new ArrayList<>()).add(new TypeFile(name));
        }
    }

    public boolean hasLocation(Location l) { return l == BASE || l == SYSTEM_MODULES || l == CLASS_OUTPUT; }
    public String inferModuleName(Location l) { return "java.base"; }
    public Location getLocationForModule(Location l, String name) {
        return "java.base".equals(name) ? BASE : null;
    }
    public Iterable<Set<Location>> listLocationsForModules(Location l) {
        return l == SYSTEM_MODULES ? List.of(Set.of(BASE)) : List.of();
    }
    public JavaFileObject getJavaFileForInput(Location l, String name, JavaFileObject.Kind kind) {
        return l == BASE && "module-info".equals(name) ? new TypeFile(name) : null;
    }
    public String inferBinaryName(Location l, JavaFileObject f) { return ((TypeFile) f).name; }
    public ClassLoader getClassLoader(Location l) { return ClassLoader.getSystemClassLoader(); }
    public Iterable<JavaFileObject> list(Location l, String pkg, Set<JavaFileObject.Kind> kinds, boolean recurse) {
        if (l != BASE || !kinds.contains(CLASS)) return List.of();
        if (pkg.isEmpty()) return List.of(new TypeFile("module-info"));
        return packages.getOrDefault(pkg, List.of());
    }

    public JavaFileObject getJavaFileForOutput(Location l, String name, JavaFileObject.Kind kind, FileObject sibling) {
        return new SimpleJavaFileObject(URI.create("mem:/" + name.replace('.', '/') + ".class"), kind) {
            public OutputStream openOutputStream() {
                ByteArrayOutputStream out = new ByteArrayOutputStream();
                code.put(name, out);
                return out;
            }
        };
    }

    private void launch() throws Exception {
        ClassLoader loader = new ClassLoader() {
            protected Class<?> findClass(String name) throws ClassNotFoundException {
                if (!code.containsKey(name)) throw new ClassNotFoundException(name);
                byte[] bytes = code.get(name).toByteArray();
                return defineClass(name, bytes, 0, bytes.length);
            }
        };
        loader.loadClass("Main").getMethod("main", String[].class).invoke(null, (Object) new String[0]);
    }

    public static boolean run(String source, String index) {
        try {
            Thread.currentThread().setContextClassLoader(ClassLoader.getSystemClassLoader());
            System.setProperty("java.vm.specification.version", "23");
            JavaCompiler compiler = ToolProvider.getSystemJavaCompiler();
            var std = compiler.getStandardFileManager(null, Locale.ROOT, StandardCharsets.UTF_8);
            CompilerBridge files = new CompilerBridge(std, index);
            JavaFileObject file = new SimpleJavaFileObject(URI.create("string:///Main.java"), SOURCE) {
                public CharSequence getCharContent(boolean ignore) { return source; }
            };
            StringWriter diagnostics = new StringWriter();
            var task = compiler.getTask(diagnostics, files, null, List.of("-proc:none"), null, List.of(file));
            boolean success = task.call();
            System.err.print(diagnostics.toString());
            if (success) files.launch();
            return success;
        } catch (Throwable ex) {
            if (ex instanceof java.lang.reflect.InvocationTargetException && ex.getCause() != null) ex = ex.getCause();
            ex.printStackTrace();
            return false;
        }
    }
}
