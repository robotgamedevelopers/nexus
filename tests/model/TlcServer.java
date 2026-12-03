import java.io.*;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.net.StandardProtocolFamily;
import java.net.URL;
import java.net.URLClassLoader;
import java.net.UnixDomainSocketAddress;
import java.nio.channels.Channels;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.rmi.Remote;
import java.rmi.server.UnicastRemoteObject;
import java.util.*;

/**
 * One JVM that runs TLC checks one after another, each in a class loader of its own, so a CI job pays the JVM's start
 * once a slot and not once a check. tests/model/tlc_server.py starts one a slot and is the client;
 * tests/model/tlc-run.cmake sends a check here when NEXUS_TLC_SERVER names the slots' directory.
 *
 * Why a class loader a check: TLC keeps its state in static fields (SANY's operator tables, TLCGlobals, the fingerprint
 * sets). Run one after another in one loader, 16 of 40 reversed witnesses came out wrong ("1 states generated"), even
 * with SANY's Context.reInit() between them; each in a loader of its own, all 40 matched a JVM a check. One check at a
 * time: System.out, System.err and java.io.tmpdir belong to the JVM. On intel, the 40 witnesses three times over on
 * four slots against a JVM a check, same flags, back to back: 2,054 and 2,013 ms a check a slot against 2,486 and
 * 2,876, every verdict and state count the same.
 *
 *   java <tlc_server.py's FLAGS> TlcServer.java <socket> <tla2tools.jar>
 *
 * A request: the check's working directory, its cap in seconds (0 for none), then TLC's arguments, each ending in a
 * NUL, then an empty item. The answer: TLC's output, then "\0tlc-server-exit <code>\n". A check past its cap ends this
 * JVM (a check cannot be stopped from outside, and one left running would spend the job's cores): the client then
 * finds the slot gone and says so.
 */
public final class TlcServer {
    public static void main(String[] args) throws Exception {
        if (args.length != 2) {
            System.err.println("usage: TlcServer <socket> <tla2tools.jar>");
            System.exit(2);
        }
        Path socket = Paths.get(args[0]);
        URL jar = Paths.get(args[1]).toUri().toURL();
        PrintStream realOut = System.out, realErr = System.err;
        Files.deleteIfExists(socket);
        ServerSocketChannel server = ServerSocketChannel.open(StandardProtocolFamily.UNIX);
        server.bind(UnixDomainSocketAddress.of(socket));
        realOut.println("tlc-server: listening on " + socket);
        realOut.flush();
        while (true) {
            try (SocketChannel client = server.accept();
                 InputStream in = new BufferedInputStream(Channels.newInputStream(client));
                 PrintStream out = new PrintStream(new BufferedOutputStream(Channels.newOutputStream(client)), true,
                                                   StandardCharsets.UTF_8)) {
                List<String> items = read(in);
                if (items.size() < 2) {
                    out.print("tlc-server: a request is a directory, a cap and TLC's arguments\n");
                    out.print("\0tlc-server-exit 253\n");
                    continue;
                }
                Path dir = Paths.get(items.get(0));
                long cap = Long.parseLong(items.get(1));
                Timer watchdog = null;
                if (cap > 0) {
                    watchdog = new Timer("tlc-server-cap", true);
                    watchdog.schedule(new TimerTask() {
                        @Override public void run() {
                            realErr.println("tlc-server: " + dir + " passed its cap of " + cap + " s; this slot ends");
                            Runtime.getRuntime().halt(3);
                        }
                    }, cap * 1000);
                }
                System.setOut(out);
                System.setErr(out);
                int code;
                try {
                    code = inThread(() -> check(dir, items.subList(2, items.size()), jar, out));
                } finally {
                    System.setOut(realOut);
                    System.setErr(realErr);
                    if (watchdog != null) watchdog.cancel();
                }
                out.flush();
                out.print("\0tlc-server-exit " + code + "\n");
                out.flush();
            } catch (IOException e) {
                realErr.println("tlc-server: a client went away: " + e.getMessage());
            }
        }
    }

    // A check runs on a thread of its own, which ends with it: what TLC leaves in that thread's ThreadLocals goes too.
    static int inThread(java.util.function.IntSupplier body) throws InterruptedException {
        int[] code = {254};
        Thread t = new Thread(null, () -> code[0] = body.getAsInt(), "tlc-check", 16L << 20);
        t.start();
        t.join();
        return code[0];
    }

    static List<String> read(InputStream in) throws IOException {
        List<String> items = new ArrayList<>();
        ByteArrayOutputStream item = new ByteArrayOutputStream();
        for (int b; (b = in.read()) != -1;) {
            if (b != 0) { item.write(b); continue; }
            String s = item.toString(StandardCharsets.UTF_8);
            item.reset();
            if (s.isEmpty()) break;
            items.add(s);
        }
        return items;
    }

    static int check(Path dir, List<String> tlcArgs, URL jar, PrintStream out) {
        // TLC resolves a module and a cfg against the process's directory, which one JVM cannot change: absolute here.
        List<String> a = new ArrayList<>();
        for (int i = 0; i < tlcArgs.size(); i++) {
            String s = tlcArgs.get(i);
            boolean path = s.endsWith(".tla") || s.endsWith(".cfg") || (i > 0 && tlcArgs.get(i - 1).equals("-metadir"));
            a.add(path ? dir.resolve(s).toString() : s);
        }
        System.setProperty("java.io.tmpdir", dir.resolve("tmp").toString());
        ClassLoader before = Thread.currentThread().getContextClassLoader();
        URLClassLoader cl = new URLClassLoader(new URL[] {jar}, ClassLoader.getPlatformClassLoader());
        try {
            Thread.currentThread().setContextClassLoader(cl);
            Class<?> toolIO = cl.loadClass("util.ToolIO");
            toolIO.getField("out").set(null, out);
            toolIO.getField("err").set(null, out);
            toolIO.getMethod("setUserDir", String.class).invoke(null, dir.toString());
            Class<?> tlcClass = cl.loadClass("tlc2.TLC");
            Object tlc = tlcClass.getConstructor().newInstance();
            boolean ok = (Boolean) tlcClass.getMethod("handleParameters", String[].class)
                .invoke(tlc, (Object) a.toArray(new String[0]));
            if (!ok) return 255;
            return (Integer) tlcClass.getMethod("process").invoke(tlc);
        } catch (InvocationTargetException e) {
            e.getCause().printStackTrace(out);
            return 254;
        } catch (Throwable t) {
            t.printStackTrace(out);
            return 254;
        } finally {
            Thread.currentThread().setContextClassLoader(before);
            unexport(cl, out);
            try {
                cl.close();
            } catch (IOException e) {
                out.println("tlc-server: the check's class loader did not close: " + e);
            }
        }
    }

    /**
     * TLC's fingerprint set is an RMI remote object (FPSet extends UnicastRemoteObject, for distributed TLC), exported
     * when it is made, and RMI's object table holds an exported object for good: with it, the check's loader and all it
     * reached: 70 MB a check left after a full GC (two 32 MB long[][] of fingerprints, and the parse trees). Each
     * object of the check's loader is unexported after it. Needs --add-opens java.rmi/sun.rmi.transport=ALL-UNNAMED,
     * and -XX:SoftRefLRUPolicyMSPerMB=0 for a soft reference that holds it as well (tlc_server.py's FLAGS says so).
     */
    static void unexport(ClassLoader cl, PrintStream out) {
        try {
            Class<?> table = Class.forName("sun.rmi.transport.ObjectTable");
            Field objTable = table.getDeclaredField("objTable");
            objTable.setAccessible(true);
            Class<?> target = Class.forName("sun.rmi.transport.Target");
            Method impl = target.getDeclaredMethod("getImpl");
            impl.setAccessible(true);
            List<Object> targets;
            Map<?, ?> m = (Map<?, ?>) objTable.get(null);
            synchronized (m) {
                targets = new ArrayList<>(m.values());
            }
            for (Object t : targets) {
                Object o = impl.invoke(t);
                if (o instanceof Remote r && o.getClass().getClassLoader() == cl) {
                    UnicastRemoteObject.unexportObject(r, true);
                }
            }
        } catch (ReflectiveOperationException | RuntimeException | java.rmi.NoSuchObjectException e) {
            out.println("tlc-server: could not unexport the check's RMI objects (its memory stays): " + e);
        }
    }
}
