import java.lang.ref.*;
public class ReferenceProcessing {
    static volatile int cleaned;
    static void check(boolean ok) {
        if (!ok) throw new AssertionError();
    }
    static void weakAndPhantom() throws Exception {
        ReferenceQueue<Object> queue = new ReferenceQueue<>();
        Object target = new Object();
        WeakReference<Object> weak = new WeakReference<>(target, queue);
        PhantomReference<Object> phantom = new PhantomReference<>(target, queue);
        check(weak.get() == target && weak.refersTo(target));
        check(phantom.get() == null && phantom.refersTo(target));
        System.gc();
        check(queue.poll() == null && phantom.refersTo(target));
        Reference.reachabilityFence(target);
        target = null;
        System.gc();
        System.gc();
        Reference<?> a = queue.remove(2000);
        Reference<?> b = queue.remove(2000);
        check((a == weak && b == phantom) || (a == phantom && b == weak));
        check(weak.refersTo(null) && phantom.refersTo(null));
        check(queue.poll() == null && !weak.enqueue() && !phantom.enqueue());
    }
    static void manual() {
        Object target = new Object();
        ReferenceQueue<Object> queue = new ReferenceQueue<>();
        WeakReference<Object> weak = new WeakReference<>(target, queue);
        weak.clear();
        check(weak.refersTo(null) && queue.poll() == null);
        check(weak.enqueue() && !weak.enqueue() && queue.poll() == weak);
        check(!weak.enqueue() && queue.poll() == null);
    }
    static class Cleanup implements Runnable {
        public void run() { cleaned++; }
    }
    static void cleaner() throws Exception {
        Cleaner cleaner = Cleaner.create();
        Object obj = new Object();
        Cleaner.Cleanable cleanable = cleaner.register(obj, new Cleanup());
        Reference.reachabilityFence(obj);
        check(cleaned == 0);
        obj = null;
        System.gc();
        for (int i = 0; i < 100 && cleaned == 0; ++i) Thread.sleep(10);
        check(cleaned == 1);
        cleanable.clean();
        check(cleaned == 1);
    }
    public static void main(String[] args) throws Exception {
        weakAndPhantom();
        System.out.println("weak and phantom");
        manual();
        System.out.println("manual");
        cleaner();
        System.out.println("cleaner");
    }
}
