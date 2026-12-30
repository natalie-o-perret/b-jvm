// Compile with javac --release 17. Linkage edits a copy of the class file.
public class Payload implements java.util.function.IntFunction<String> {
    public String apply(int n) {
        if (n == -1) return System.out.toString();
        if (n == -2) return Integer.toBinaryString(n);
        return "fixture:" + n;
    }
}
