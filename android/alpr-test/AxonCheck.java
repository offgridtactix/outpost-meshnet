import org.luaj.vm2.*;
import org.luaj.vm2.compiler.LuaC;
import org.luaj.vm2.lib.*;
import java.io.*;
import java.nio.file.*;

/**
 * Bare-JVM check for Flock Off 1.2.0's Axon Signal module: runs
 * the real main.lua under the vendored LuaJ against stub host
 * namespaces (axon-stub.lua) that deliberately provide NO `ble`
 * global -- today's host -- and verifies the app boots, the
 * Status screen carries the module state, the Axon screen renders
 * its gate status and honest-limits About copy, and the module
 * toggle works. It then loads axon-engine-test.lua, which drives
 * the matching/persistence engine through the AXON_TEST hook the
 * driver appends to the app chunk (test-only; the shipped file
 * has no hook and an empty, unvalidated signature pack).
 *
 * Args: <main.lua> <stub.lua> <engine-test.lua>
 */
public class AxonCheck {
    static Globals g;
    static int failures = 0;

    static void expect(String stage, String needle) {
        LuaTable cap = (LuaTable) g.get("CAP");
        boolean found = false;
        for (int i = 1; i <= cap.length(); i++)
            if (cap.get(i).tojstring().contains(needle)) found = true;
        System.out.println((found ? "PASS " : "FAIL ") + stage +
            " shows: " + needle);
        if (!found) failures++;
    }

    static void dump(String stage) {
        System.out.println("== " + stage + " ==");
        LuaTable cap = (LuaTable) g.get("CAP");
        for (int i = 1; i <= cap.length(); i++)
            System.out.println(cap.get(i).tojstring());
        g.set("CAP", new LuaTable());
    }

    static void tap(String label) {
        LuaValue b = ((LuaTable) g.get("BUTTONS")).get(label);
        if (!b.isfunction()) {
            System.out.println("FAIL MISSING BUTTON: " + label);
            failures++;
            return;
        }
        b.call();
    }

    public static void main(String[] a) throws Exception {
        g = new Globals();
        g.load(new BaseLib());
        g.load(new PackageLib());
        g.load(new TableLib());
        g.load(new StringLib());
        g.load(new MathLib());
        g.load(new CoroutineLib());
        g.load(new DebugLib());
        LoadState.install(g);
        LuaC.install(g);
        try (InputStream is = new FileInputStream(a[1])) {
            g.load(is, "@stub", "t", g).call();
        }
        // The shipped chunk plus a test-only hook exposing the
        // module's locals to the engine assertions.
        String src = Files.readString(Path.of(a[0])) +
            "\nAXON_TEST = { match = axon_match, window = axon_on_window," +
            " pack = AXON_PACK, events = axon_events," +
            " surface = axon_scan_surface }\n";
        g.load(src, "@flockoff").call();
        expect("boot", "TEXT: Axon Signal: Off");
        expect("boot", "BUTTON: Axon Signal");
        dump("BOOT (status, no-ble host)");
        tap("Axon Signal");
        expect("axon", "TEXT: Validation gate: NOT RUN");
        expect("axon", "TEXT: Validated signatures: 0");
        expect("axon", "TEXT: This host build has no Bluetooth scan");
        expect("axon", "TEXT: Paired or docked devices advertise");
        expect("axon", "TEXT: Detection is probabilistic, never");
        expect("axon", "TEXT: No detection never means no");
        dump("AXON SCREEN");
        tap("Axon Signal: OFF");
        expect("axon-on", "TEXT: Axon Signal: On - validation pending");
        dump("AXON TOGGLED ON");
        // Engine assertions print their own PASS/FAIL lines; any
        // FAIL in them is counted by the caller's grep, and a Lua
        // error here fails the run outright.
        try (InputStream is = new FileInputStream(a[2])) {
            g.load(is, "@engine", "t", g).call();
        }
        tap("Alert Log");
        expect("log", "ITEM: Nov 13, 2025  Axon Signal Detected Nearby");
        dump("ALERT LOG AFTER ENGINE EVENTS");
        System.out.println(failures == 0
            ? "AXONCHECK UI: ALL PASS" : "AXONCHECK UI: FAILURES=" + failures);
        if (failures > 0) System.exit(1);
    }
}
