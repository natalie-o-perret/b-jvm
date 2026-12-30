import java.util.AbstractList;
import java.util.List;

public class InterfaceDefaults {
    interface Root { default int value() { return 1; } }
    interface Left extends Root {}
    interface Right extends Root { default int value() { return 2; } }
    static class First implements Left, Right {}
    static class Second implements Right, Left {}
    static class Parent implements Left {}
    static class Child extends Parent implements Right {}
    static class Explicit extends Child { public int value() { return 3; } }

    static int read(Root root) { return root.value(); }

    // List.spliterator refines Collection.spliterator and Iterable.spliterator.
    // The superclass supplies a path to Collection independent of List.
    static class Items extends AbstractList<String> implements List<String> {
        public String get(int index) { return "item"; }
        public int size() { return 3; }
    }

    public static void main(String[] args) {
        if (read(new First()) != 2 || read(new Second()) != 2 ||
            read(new Child()) != 2 || read(new Explicit()) != 3)
            throw new AssertionError();
        Iterable<String> items = new Items();
        if (items.spliterator().getExactSizeIfKnown() != 3)
            throw new AssertionError();
        System.out.println("most specific default");
    }
}
