// Optional class-file fixture. Each reject* method must be left to the
// interpreter before any bytecode runs, even if a prefix could be compiled.
public class JitProbe {
    static int counter;

    static int accept(int n) {
        int result = 0;
        for (int i = 0; i < n; ++i) result += i * 3;
        return result;
    }

    static int rejectDivision(int n) { return 100 / n; }
    static long rejectRemainder(long n) { return 100L % n; }
    static int rejectArray(int[] data) { return data[1]; }
    static void rejectStore(double[] data) { data[1] = 4.5; }
    static Object rejectAllocation() { return new Object(); }
    static int[] rejectNewArray(int size) { return new int[size]; }
    static void rejectThrow(RuntimeException e) { throw e; }
    static String rejectConstant() { return "unresolved"; }
    static Class<?> rejectClass() { return JitProbe.class; }
    static String rejectCast(Object o) { return (String)o; }
    static int rejectAfterPrefix(int x) {
        int y = x + 1;
        if (y < 0) return 7;
        counter = y;
        return counter;
    }

    public static void main(String[] args) {
        for (String arg : args) System.out.println(accept(Integer.parseInt(arg)));
    }
}
