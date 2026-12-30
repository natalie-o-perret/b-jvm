import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandleInfo;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

// JDK 21 and 23 resolve a MemberName with a name, descriptor and reference kind.
// Neither runtime declares the old MethodHandleNatives.getMembers entry point.
public class MemberResolution {
    public int value;

    public MemberResolution(int value) { this.value = value; }
    public int plus(int n) { return value + n; }
    public static String choose(int n) { return "integer"; }
    public static String choose(String s) { return "string"; }

    static void check(boolean ok) {
        if (!ok) throw new AssertionError();
    }

    public static void main(String[] args) throws Throwable {
        MethodHandles.Lookup lookup = MethodHandles.lookup();
        Class<?> type = MemberResolution.class;

        MethodHandle integer = lookup.findStatic(type, "choose", MethodType.methodType(String.class, int.class));
        MethodHandle string = lookup.findStatic(type, "choose", MethodType.methodType(String.class, String.class));
        check("integer".equals((String)integer.invokeExact(42)));
        check("string".equals((String)string.invokeExact("42")));
        MethodHandleInfo info = lookup.revealDirect(integer);
        check(info.getDeclaringClass() == type && "choose".equals(info.getName()));
        check(info.getReferenceKind() == MethodHandleInfo.REF_invokeStatic);
        check(info.getMethodType().equals(integer.type()));
        System.out.println("overloads");

        MethodHandle ctor = lookup.findConstructor(type, MethodType.methodType(void.class, int.class));
        MemberResolution instance = (MemberResolution)ctor.invokeExact(40);
        MethodHandle add = lookup.findVirtual(type, "plus", MethodType.methodType(int.class, int.class));
        check((int)add.invokeExact(instance, 2) == 42);
        System.out.println("constructor and method");

        MethodHandle get = lookup.findGetter(type, "value", int.class);
        MethodHandle set = lookup.findSetter(type, "value", int.class);
        set.invokeExact(instance, 7);
        check((int)get.invokeExact(instance) == 7 && instance.value == 7);
        System.out.println("field access");

        try {
            lookup.findStatic(type, "choose", MethodType.methodType(String.class, long.class));
            throw new AssertionError();
        } catch (NoSuchMethodException expected) {}
        try {
            lookup.findGetter(type, "value", long.class);
            throw new AssertionError();
        } catch (NoSuchFieldException expected) {}
        check("integer".equals((String)integer.invokeExact(4)));
        System.out.println("descriptor mismatch");
    }
}
