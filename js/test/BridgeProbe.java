public class BridgeProbe {
    public static class Broken {
        static int value = Integer.parseInt("broken");
    }

    private final String kind;

    public BridgeProbe(int value) { kind = "int"; }
    public BridgeProbe(String value) { kind = "string"; }
    public String label(int value) { return kind + ":int"; }
    public String label(String value) { return kind + ":string"; }

    public static String select(int value) { return "int"; }
    public static String select(long value) { return "long"; }
    public static String select(double value) { return "double"; }
    public static String select(boolean value) { return "boolean"; }
    public static String select(String value) { return "string"; }
    public static String select(Object value) { return "object"; }
    public static String select(BridgeProbe value) { return "probe"; }
    public static String select(int a, int b) { return "pair"; }

    public static CharSequence text() { return new StringBuilder("hello"); }
    public static String match(CharSequence s) { return "sequence"; }
    public static String match(Object s) { return "object"; }
    public static String mixed(int i, double d) { return "left"; }
    public static String mixed(double d, int i) { return "right"; }


    public static String array(int[] values) { return "ints"; }
    public static String array(String[] values) { return "strings"; }
    public static int[] ints() { return new int[]{3, 5}; }

    public static char echo(char value) { return value; }
    public static String echo(String value) { return value; }

    public static int plusOne(int x) { return x + 1; }

    // A CPU workload with a single bridge crossing per sample.
    public static int sumPrimesBelow(int limit) {
        boolean[] composite = new boolean[limit];
        int sum = 0;
        for (int p = 2; p < limit; p++) {
            if (composite[p]) continue;
            sum += p;
            if ((long)p * p < limit) {
                for (int i = p * p; i < limit; i += p) composite[i] = true;
            }
        }
        return sum;
    }

    public static void printMessage() { System.out.println("dispose-me"); }
    public static int pause(int ms) throws InterruptedException {
        Thread.sleep(ms);
        return ms;
    }

    private static java.lang.ref.WeakReference<Object> discarded() {
        return new java.lang.ref.WeakReference<>(new Object());
    }

    public static String collect() {
        Object lock = new Object();
        int id = System.identityHashCode(lock);
        java.lang.ref.WeakReference<Object> weak = discarded();
        java.lang.ref.WeakReference<Object> live = new java.lang.ref.WeakReference<>(lock);
        byte[][] data = new byte[31][];
        Object[] cycle = new Object[]{null, data};
        cycle[0] = cycle;
        synchronized (lock) {
            for (int i = 0; i < 12288; i++) {
                byte[] chunk = new byte[8192];
                chunk[8191] = (byte)i;
                data[i % data.length] = chunk;
                if ((i & 2047) == 0) System.gc();
            }
            if (weak.get() != null || live.get() != lock) return "references";
            if (System.identityHashCode(lock) != id) return "monitor";
            if (cycle[0] != cycle || cycle[1] != data) return "cycle";
            for (int i = 12288 - data.length; i < 12288; ++i) {
                if (data[i % data.length][8191] != (byte)i) return "array";
            }
        }
        return "ok";
    }

    public static int feature() { return Runtime.version().feature(); }

    public static boolean modules() {
        Module base = String.class.getModule();
        return base != null && "java.base".equals(base.getName()) &&
            int.class.getModule() == base && int[][].class.getModule() == base &&
            Object[].class.getModule() == base && BridgeProbe.class.getModule() != base &&
            BridgeProbe[][].class.getModule() == BridgeProbe.class.getModule();
    }
}
