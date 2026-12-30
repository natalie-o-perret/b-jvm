// The standalone harness exports each frame* method. The browser test calls
// the same bytecode through Bovine so a side exit has a real caller to resume.
public final class DeoptProbe {
    static int frameDiv(int n, int d) { return n / d; }
    static int frameRem(int n, int d) { return n % d; }
    static long frameLongDiv(long n, long d) { return n / d; }
    static long frameLongRem(long n, long d) { return n % d; }
    static long frameConversions(float a, double b) { return (long)a + (long)b; }
    static int frameLength(int[] a) { return a.length; }
    static int frameLoad(int[] a, int i) { return a[i]; }
    static void frameStore(double[] a, int i, double value) { a[i] = value; }
    static void frameThrow(RuntimeException e) { throw e; }
    static String frameCast(Object o) { return (String) o; }
    static Object frameNew() { return new Object(); }
    static String[] frameObjects(int n) { return new String[n]; }

    static int frameAllocate(int[] a, int length) {
        // a is live on both the operand stack and in a local during newarray.
        a[0] = new int[length].length;
        return a[0];
    }

    static int frameLoop(int[] a, int n) {
        for (int i = 0; i < n; ++i) a[0]++;
        return a[0];
    }

    // Both continue and break leave nested conditionals. Incorrect immediate
    // dominators can otherwise produce a branch outside its enclosing block.
    static int frameScan(int i, int[] a) {
        int r = 1;
        for (int j = 0; j < 32; ++j) {
            if ((i & (1 << j)) == 0) {
                a[j] = r;
                if (i % 3 == 2) ++r;
                else if (i % 4 == 2) ++r;
                else r *= 13;
            } else if (i < j) {
                r *= 5;
                if (j % 7 == 4) continue;
            } else {
                r += j;
                if (i % 2 == 0) {
                    ++r;
                    if (r > 7 && (i & 0x20) != 0) break;
                }
            }
            if ((j & 3) == 3) r ^= a[j - 1] + j;
        }
        return r;
    }

    private static int suffix(int n, long x, float y, double z, int[] a) {
        return n + (int)x + (int)y + (int)z + a[0];
    }

    static int frameCall(int n, long x, float y, double z, int[] a) {
        a[0]++;  // must not be repeated when resuming at the call
        n += 3;
        return 7 + suffix(n, x, y, z, a);
    }

    private static int catchAllocation(int[] a, int n) {
        int[] keep = a;
        int value = a[0] + 37;
        try {
            return new int[n].length;
        } catch (NegativeArraySizeException e) {
            // Both a primitive local and a reference must survive the upcall.
            return value + keep[0];
        }
    }

    // Warm the callees without making the driver itself hot.
    public static void warm() {
        RuntimeException failure = new RuntimeException();
        int[] a = {1};
        double[] b = new double[1];
        for (int i = 0; i < 40; ++i) {
            frameDiv(i, 2);
            frameRem(i, 2);
            frameLongDiv(i, 2);
            frameLongRem(i, 2);
            if (frameConversions(Float.NEGATIVE_INFINITY, Double.NaN) != Long.MIN_VALUE ||
                frameConversions(-3.5f, 8589934592.0) != 8589934589L) throw new AssertionError(i);
            frameLength(a);
            frameLoad(a, 0);
            frameStore(b, 0, i);
            try { frameThrow(failure); } catch (RuntimeException e) {
                if (e != failure) throw e;
            }
            frameCast("ok");
            frameNew();
            frameObjects(3);
            frameAllocate(a, 3);
            frameLoop(a, 4);
            frameCall(1, 2, 3, 4, a);
            catchAllocation(a, 1);
        }
    }

    // The browser checks the result and the JIT counters after each call.
    // Keep this driver below the compilation threshold.
    public static int probe(int id) {
        int[] a = {1};
        RuntimeException failure = new RuntimeException();
        try {
            switch (id) {
                case 0: return frameDiv(Integer.MIN_VALUE, -1);
                case 1: return frameDiv(42, 0);
                case 2: return frameRem(42, 0);
                case 3: return (int)frameLongDiv(42, 0);
                case 4: return (int)frameLongRem(42, 0);
                case 5: return frameLength(null);
                case 6: return frameLoad(null, 0);
                case 7: return frameLoad(a, -1);
                case 8: frameStore(new double[1], 1, 0.5); break;
                case 9: frameThrow(failure); break;
                case 10: return frameCall(1, 2, 3, 4, a);
                case 11: return frameLoop(a, 12000);
                case 12: return frameAllocate(a, -1);
                case 13: return frameObjects(-1).length;
                case 14: return frameCast(a).length();
                default: throw new AssertionError(id);
            }
        } catch (ArithmeticException e) { return -1; }
        catch (NullPointerException e) { return -2; }
        catch (ArrayIndexOutOfBoundsException e) { return -3; }
        catch (NegativeArraySizeException e) { return -4; }
        catch (ClassCastException e) { return -5; }
        catch (RuntimeException e) { if (e == failure) return -6; throw e; }
        throw new AssertionError("Expected exception");
    }

    public static int localHandler() { return catchAllocation(new int[]{3}, -1); }

    public static int stress(int count) {
        // 12,288 compiled allocations exceed the default 64 MiB heap. The
        // changing length also detects stale values after a moving collection.
        for (int i = 0; i < count; ++i) {
            int[] a = new int[1];
            int n = 2048 + (i & 31);
            if (frameAllocate(a, n) != n || a[0] != n) throw new AssertionError(i);
        }
        return count;
    }

    public static void main(String[] args) {
        if (args.length != 0) {
            for (String arg : args) System.out.println(frameScan(Integer.parseInt(arg), new int[32]));
            return;
        }
        warm();
        for (int i = 0; i < 15; i++) System.out.println(probe(i));
        System.out.println(localHandler());
    }
}
