import java.io.FileInputStream;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.invoke.WrongMethodTypeException;
import java.lang.reflect.Array;

public class Linkage {
    static int initialisations;
    static class Broken {
        static { if (++initialisations == 1) throw new IllegalStateException(); }
    }

    static class Loader extends ClassLoader {
        Class<?> supplied;
        Loader() { super(null); }

        public Class<?> loadClass(String name) throws ClassNotFoundException {
            return supplied != null ? supplied : super.loadClass(name);
        }

        Class<?> define(byte[] data) {
            return defineClass("Payload", data, 0, data.length);
        }

        Class<?> defineSlice(String name, byte[] bytes, int offset, int length) {
            return defineClass(name, bytes, offset, length);
        }

        Class<?> initiated() { return findLoadedClass("Payload"); }
    }

    static void check(boolean ok) {
        if (!ok) throw new AssertionError();
    }

    static byte[] payload() throws Exception {
        byte[] bytes;
        try (FileInputStream in = new FileInputStream("test_files/linkage/Payload.class")) {
            bytes = new java.io.DataInputStream(in).readAllBytes();
        }
        return bytes;
    }

    static void loaders() throws Exception {
        byte[] bytes = payload();
        Loader anonymous = new Loader();
        byte[] padded = new byte[bytes.length + 17];
        System.arraycopy(bytes, 0, padded, 13, bytes.length);
        check(anonymous.defineSlice(null, padded, 13, bytes.length) == anonymous.initiated());
        try {
            new Loader().defineSlice("Mismatched", bytes, 0, bytes.length);
            throw new AssertionError();
        } catch (NoClassDefFoundError expected) {}
        try {
            anonymous.defineSlice(null, padded, 18, bytes.length);
            throw new AssertionError();
        } catch (IndexOutOfBoundsException expected) {}
        byte[] missing = bytes.clone();
        replaceLastByte(missing, "java/util/function/IntFunction", 'Z');
        try {
            new Loader().define(missing);
            throw new AssertionError();
        } catch (NoClassDefFoundError expected) {
            check(expected.getCause() instanceof ClassNotFoundException);
        }
        Loader a = new Loader();
        Loader b = new Loader();
        try {
            Class.forName("[", false, a);
            throw new AssertionError();
        } catch (ClassNotFoundException expected) {}
        Class<?> p = a.define(bytes);
        Class<?> q = b.define(bytes);
        check(p != q && p.getClassLoader() == a && q.getClassLoader() == b);
        check(p.getModule() == a.getUnnamedModule());
        check(q.getModule() == b.getUnnamedModule() && p.getModule() != q.getModule());
        check(p.getModule().getClassLoader() == a);
        check(!p.getModule().isNamed() && p.getModule().canRead(Object.class.getModule()));
        System.gc();
        check(p.getModule() == a.getUnnamedModule());
        Loader delegate = new Loader();
        delegate.supplied = String.class;
        try {
            Class.forName("Payload", false, delegate);
            throw new AssertionError();
        } catch (ClassNotFoundException expected) {}
        check(delegate.initiated() == null);
        delegate.supplied = q;
        check(Class.forName("Payload", false, delegate) == q);
        check(delegate.initiated() == q);
        check(Class.forName("[LPayload;", false, delegate).getModule() == b.getUnnamedModule());
        check(Class.forName("[LPayload;", false, delegate).getComponentType() == q);
        try {
            delegate.define(bytes);
            throw new AssertionError();
        } catch (LinkageError expected) {}
    }

    public static int sum(int... xs) {
        int n = 0;
        for (int x : xs) n += x;
        return n;
    }

    static void handles() throws Throwable {
        try {
            MethodHandles.lookup().findStatic(Linkage.class, "missing", MethodType.methodType(int.class));
            throw new AssertionError();
        } catch (NoSuchMethodException expected) {}
        try {
            MethodHandles.lookup().findGetter(Linkage.class, "missing", int.class);
            throw new AssertionError();
        } catch (NoSuchFieldException expected) {}
        MethodHandle id = MethodHandles.identity(int.class);
        check((int)id.invokeExact(42) == 42);
        try {
            id.invokeExact(42); // Return type is void at this call site.
            throw new AssertionError();
        } catch (WrongMethodTypeException expected) {}
        try {
            int ignored = (int)id.invokeExact(42L);
            throw new AssertionError();
        } catch (WrongMethodTypeException expected) {}
        MethodHandle sum = MethodHandles.lookup().findStatic(Linkage.class, "sum",
            MethodType.methodType(int.class, int[].class));
        check(sum.isVarargsCollector());
        check((int)sum.invoke(7, 8, 9) == 24);
        check((int)sum.invoke() == 0);
        check((int)sum.invokeExact(new int[]{6, 8}) == 14);
    }

    static void replaceLastByte(byte[] bytes, String text, char replacement) {
        byte[] marker = text.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        outer: for (int i = 0; i <= bytes.length - marker.length; ++i) {
            for (int j = 0; j < marker.length; ++j)
                if (bytes[i + j] != marker[j]) continue outer;
            bytes[i + marker.length - 1] = (byte)replacement;
            return;
        }
        throw new AssertionError(text);
    }

    static void bootstrap() throws Throwable {
        // Keep the class valid, but refer to missing members and remove the
        // argument placeholder from javac's StringConcatFactory recipe.
        byte[] bytes = payload();
        replaceLastByte(bytes, "fixture:\001", '!');
        replaceLastByte(bytes, "\000\003out", 'x');
        replaceLastByte(bytes, "toBinaryString", 'x');
        Class<?> bad = new Loader().define(bytes);
        java.util.function.IntFunction<?> value =
            (java.util.function.IntFunction<?>)bad.getConstructor().newInstance();
        for (int i = 0; i < 2; i++) {
            try {
                value.apply(-1);
                throw new AssertionError();
            } catch (NoSuchFieldError expected) {}
            try {
                value.apply(-2);
                throw new AssertionError();
            } catch (NoSuchMethodError expected) {}
            try {
                value.apply(i);
                throw new AssertionError();
            } catch (BootstrapMethodError expected) {
                if (i == 0) check(expected.getCause() instanceof java.lang.invoke.StringConcatException);
            }
            if (i == 0) System.gc();
        }
    }

    static void arrays() {
        try {
            Array.set(null, 0, "x");
            throw new AssertionError();
        } catch (NullPointerException expected) {}
        Object[] numbers = new Number[2];
        Array.set(numbers, 0, 3);
        Array.set(numbers, 1, null);
        check(numbers[0].equals(3) && numbers[1] == null);
        try {
            Array.set(numbers, 0, "bad");
            throw new AssertionError();
        } catch (IllegalArgumentException expected) {}
        Object[] arrays = {new boolean[1], new byte[1], new short[1], new char[1], new int[1],
                           new long[1], new float[1], new double[1]};
        Object[] values = {true, (byte)-3, (short)-50, 'A', -42, 4L, 3.25f, 4.5d};
        for (int i = 0; i < arrays.length; ++i) {
            for (int j = 0; j < values.length; ++j) {
                boolean allowed = i == j || (i > j && j > 0 && i != 3);
                try {
                    Array.set(arrays[i], 0, values[j]);
                    check(allowed);
                    if (i == j) check(Array.get(arrays[i], 0).equals(values[j]));
                } catch (IllegalArgumentException e) { check(!allowed); }
            }
        }
        try {
            Array.set(new int[1], 0, null);
            throw new AssertionError();
        } catch (IllegalArgumentException expected) {}
        try {
            Array.set(numbers, 2, null);
            throw new AssertionError();
        } catch (ArrayIndexOutOfBoundsException expected) {}
    }

    public static void main(String[] args) throws Throwable {
        try {
            new Broken();
            throw new AssertionError();
        } catch (ExceptionInInitializerError e) { check(e.getCause() instanceof IllegalStateException); }
        try {
            new Broken();
            throw new AssertionError();
        } catch (NoClassDefFoundError expected) { check(initialisations == 1); }
        System.out.println("initialisation");
        loaders();
        System.out.println("loaders");
        handles();
        System.out.println("method handles");
        arrays();
        System.out.println("arrays");
        bootstrap();
        System.out.println("bootstrap");
    }
}
