import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.invoke.VarHandle;
import java.lang.invoke.WrongMethodTypeException;

public class SignatureCalls {
    private static void check(boolean ok) {
        if (!ok) throw new AssertionError();
    }

    private static long plus(long x, int y) {
        return x + y;
    }

    private static void exact() throws Throwable {
        MethodHandle add = MethodHandles.lookup().findStatic(SignatureCalls.class, "plus",
            MethodType.methodType(long.class, long.class, int.class));
        check((long)add.invokeExact(0x100000000L, 3) == 0x100000003L);
        try {
            long ignored = (long)add.invokeExact(1, 2);
            throw new AssertionError();
        } catch (WrongMethodTypeException expected) {}
        try {
            add.invokeExact(1L, 2);
            throw new AssertionError();
        } catch (WrongMethodTypeException expected) {}
        check((double)add.invoke(5, (byte)2) == 7.0);
        check((Long)add.invoke(Integer.valueOf(8), Integer.valueOf(4)) == 12L);
        add.invoke(6, 8);
        try {
            int ignored = (int)add.invoke(1L, 2);
            throw new AssertionError();
        } catch (WrongMethodTypeException expected) {}
    }

    private int answer() {
        return 42;
    }

    private static void references() throws Throwable {
        MethodHandle length = MethodHandles.lookup().findVirtual(String.class, "length",
            MethodType.methodType(int.class));
        Object input = "hello";
        check((int)length.invokeExact("abc") == 3);
        check((long)length.invoke(input) == 5L);
        try {
            int ignored = (int)length.invokeExact(input);
            throw new AssertionError();
        } catch (WrongMethodTypeException expected) {}
        try {
            int ignored = (int)length.invoke((Object)Integer.valueOf(4));
            throw new AssertionError();
        } catch (ClassCastException expected) {}
        try {
            int ignored = (int)length.invokeExact((String)null);
            throw new AssertionError();
        } catch (NullPointerException expected) {}
        MethodHandle interfaceLength = MethodHandles.lookup().findVirtual(CharSequence.class, "length",
            MethodType.methodType(int.class));
        try {
            int ignored = (int)interfaceLength.invokeExact((CharSequence)null);
            throw new AssertionError();
        } catch (NullPointerException expected) {}
        MethodHandle special = MethodHandles.lookup().findSpecial(SignatureCalls.class, "answer",
            MethodType.methodType(int.class), SignatureCalls.class);
        check((int)special.invokeExact(new SignatureCalls()) == 42);
        try {
            int ignored = (int)special.invokeExact((SignatureCalls)null);
            throw new AssertionError();
        } catch (NullPointerException expected) {}
    }

    private static void variables() {
        VarHandle elements = MethodHandles.arrayElementVarHandle(int[].class);
        int[] arr = {8};
        check((int)elements.get(arr, 0) == 8);
        elements.set(arr, 0, 12);
        check(elements.compareAndSet(arr, 0, 12, 20));
        check(!elements.compareAndSet(arr, 0, 12, 99));
        check((int)elements.getAndAdd(arr, 0, 22) == 20);
        check((int)elements.getVolatile(arr, 0) == 42);
        check((long)elements.get(arr, 0) == 42L);
        check((int)elements.withInvokeExactBehavior().get(arr, 0) == 42);
        elements.set(arr, 0, (byte)-3);
        check((long)elements.get(arr, 0) == -3L);
        check((Integer)elements.get(arr, 0) == -3);
        try {
            int ignored = (int)elements.get(arr);
            throw new AssertionError();
        } catch (WrongMethodTypeException expected) {}
        try {
            long ignored = (long)elements.withInvokeExactBehavior().get(arr, 0);
            throw new AssertionError();
        } catch (WrongMethodTypeException expected) {}
    }

    public static void main(String[] args) throws Throwable {
        exact();
        System.out.println("exact and adapted");
        references();
        System.out.println("references");
        variables();
        System.out.println("variables");
    }
}
