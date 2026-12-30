import java.lang.ref.PhantomReference;
import java.lang.ref.Reference;
import java.lang.ref.ReferenceQueue;
import java.lang.ref.WeakReference;

@SuppressWarnings({"deprecation", "removal"})
public class Finalization {
    static volatile Object resurrected;
    static volatile int total;

    static class Base {
        protected void finalize() {
            resurrected = this;
            record();
        }
    }

    static class Child extends Base {}

    static class Pair implements Cloneable {
        Pair other;
        public Pair copy() throws CloneNotSupportedException { return (Pair)super.clone(); }
        protected void finalize() { record(); }
    }

    static synchronized void record() { ++total; }

    static void check(boolean ok) {
        if (!ok) throw new AssertionError();
    }

    static void cycle() throws CloneNotSupportedException {
        Pair a = new Pair();
        Pair b = a.copy();
        a.other = b;
        b.other = a;
    }

    static void awaitCount(int n) throws InterruptedException {
        for (int i = 0; i < 100 && total < n; ++i) Thread.sleep(10);
        check(total == n);
    }

    public static void main(String[] args) throws Exception {
        Object target = new Child();
        ReferenceQueue<Object> queue = new ReferenceQueue<>();
        WeakReference<Object> weak = new WeakReference<>(target, queue);
        PhantomReference<Object> phantom = new PhantomReference<>(target, queue);
        System.gc();
        check(total == 0);
        Reference.reachabilityFence(target);
        target = null;
        System.gc();
        System.gc();
        check(queue.remove(2000) == weak);
        awaitCount(1);
        check(resurrected != null && weak.get() == null && queue.poll() == null);
        check(phantom.refersTo(resurrected));
        System.out.println("resurrected");
        resurrected = null;
        System.gc();
        check(phantom == queue.remove(2000));
        check(phantom.refersTo(null) && total == 1);
        System.out.println("finalized once");
        cycle();
        System.gc();
        System.runFinalization();
        awaitCount(3);
        System.out.println("cloned cycle");
    }

    public static class Disabled {
        public static void main(String[] args) throws Exception {
            Object target = new Child();
            ReferenceQueue<Object> queue = new ReferenceQueue<>();
            PhantomReference<Object> phantom = new PhantomReference<>(target, queue);
            target = null;
            System.gc();
            check(phantom == queue.remove(2000));
            check(phantom.refersTo(null) && total == 0 && resurrected == null);
            System.out.println("disabled");
        }
    }
}
