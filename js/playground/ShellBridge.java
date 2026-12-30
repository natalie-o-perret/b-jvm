import java.util.Map;
import jdk.jshell.JShell;
import jdk.jshell.Snippet;
import jdk.jshell.execution.LocalExecutionControlProvider;

/** A single JShell session in the worker. Stop or Reset discards the worker. */
public final class ShellBridge {
    private static JShell shell;

    public static boolean eval(String source) {
        try {
            if (shell == null) {
                Thread.currentThread().setContextClassLoader(ClassLoader.getSystemClassLoader());
                System.setProperty("java.vm.specification.version", "23");
                shell = JShell.builder().executionEngine(new LocalExecutionControlProvider(), Map.of()).build();
            }
            boolean ok = true;
            for (var event : shell.eval(source)) {
                if (event.causeSnippet() != null) continue;
                if (event.exception() != null) {
                    event.exception().printStackTrace();
                    ok = false;
                } else if (event.status() != Snippet.Status.VALID) {
                    System.err.println(event.status());
                    shell.diagnostics(event.snippet()).forEach(d -> System.err.println(d.getMessage(null)));
                    ok = false;
                } else if (event.value() != null) {
                    System.out.println(event.value());
                } else {
                    System.out.println(event.snippet().kind());
                }
            }
            return ok;
        } catch (Throwable ex) {
            ex.printStackTrace();
            return false;
        }
    }
}
