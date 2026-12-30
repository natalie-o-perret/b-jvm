import java.io.DataInputStream;
import java.io.FileInputStream;
import java.util.Arrays;

// Compile with javac --release 27 ClassFileVersions.java. The real 71.0
// fixture is also used to test individual header fields in isolation.
class Versioned {
    static int twice(int n) { return n * 2; }
}

public class ClassFileVersions extends ClassLoader {
    private static void load(byte[] bytes) {
        new ClassFileVersions().defineClass(null, bytes, 0, bytes.length);
    }

    private static byte[] header(byte[] source, int major, int minor) {
        byte[] bytes = source.clone();
        bytes[4] = (byte)(minor >>> 8);
        bytes[5] = (byte)minor;
        bytes[6] = (byte)(major >>> 8);
        bytes[7] = (byte)major;
        return bytes;
    }

    private static void reject(byte[] bytes, Class<?> expected) {
        try {
            load(bytes);
            throw new AssertionError("Unexpectedly accepted a class file");
        } catch (ClassFormatError error) {
            // UnsupportedClassVersionError is a subclass of ClassFormatError.
            if (error.getClass() != expected) throw error;
        }
    }

    public static void main(String[] args) throws Exception {
        byte[] source;
        try (DataInputStream in = new DataInputStream(
                new FileInputStream("test_files/classfile_versions/Versioned.class"))) {
            source = in.readAllBytes();
        }
        if (!Arrays.equals(source, header(source, 71, 0)) || Versioned.twice(21) != 42)
            throw new AssertionError("Expected javac --release 27 class files");
        load(source);
        System.out.println("Java 27");
        load(header(source, 45, 0));
        load(header(source, 45, 3));
        load(header(source, 55, 65535));
        for (int major = 56; major <= 70; ++major)
            load(header(source, major, 0));
        System.out.println("legacy versions");
        reject(header(source, 44, 0), UnsupportedClassVersionError.class);
        reject(header(source, 72, 0), UnsupportedClassVersionError.class);
        reject(header(source, 65535, 0), UnsupportedClassVersionError.class);
        reject(header(source, 56, 1), UnsupportedClassVersionError.class);
        reject(header(source, 71, 42), UnsupportedClassVersionError.class);
        reject(header(source, 70, 65535), UnsupportedClassVersionError.class);
        reject(header(source, 71, 65535), UnsupportedClassVersionError.class);
        System.out.println("unsupported versions");
        reject(Arrays.copyOf(source, 7), ClassFormatError.class);
        byte[] wrongMagic = header(source, 72, 0);
        wrongMagic[0] = 0;
        reject(wrongMagic, ClassFormatError.class);
        System.out.println("malformed headers");
    }
}
