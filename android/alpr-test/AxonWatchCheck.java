import org.luaj.vm2.*;
import org.luaj.vm2.compiler.LuaC;
import org.luaj.vm2.lib.*;
import java.io.*;
import java.nio.file.*;

/**
 * Bare-JVM check for the standalone Axon Signal Watch app
 * (v1.0.0): runs the real main.lua under the vendored LuaJ
 * against a stub host (axonwatch-stub.lua) that deliberately
 * provides NO `ble` global -- today's host -- and no map/alert/
 * pos namespaces at all, and verifies the app boots, the Status
 * screen carries the pack/gate state, the Settings screen
 * renders its toggles with the right defaults and the toggle
 * works, the About screen renders the spec-14.1 honest-limits
 * copy, and -- via axon-engine-test.lua and the AXON_TEST hook
 * the driver appends to the app chunk (test-only; the shipped
 * file has no hook and an empty, unvalidated signature pack) --
 * the matching/persistence engine behaves, with the fired event
 * landing in the app's own Alert Log with the exact text.
 *
 * Args: <main.lua> <stub.lua> <engine-test.lua>
 */
public class AxonWatchCheck {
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
        // engine's locals to the engine assertions.
        String src = Files.readString(Path.of(a[0])) +
            "\nAXON_TEST = { match = axon_match, window = axon_on_window," +
            " pack = AXON_PACK, events = axon_events," +
            " surface = axon_scan_surface }\n";
        g.load(src, "@axonwatch").call();
        expect("boot", "TEXT: Axon Signal: Off");
        expect("boot", "TEXT: Validation gate: NOT RUN");
        expect("boot", "TEXT: Validated signatures: 0");
        expect("boot", "TEXT: This host build has no Bluetooth scan");
        expect("boot", "BUTTON: Settings");
        expect("boot", "BUTTON: Alert Log");
        expect("boot", "BUTTON: About");
        dump("BOOT (status, no-ble host)");
        tap("About");
        expect("about", "TEXT: Paired or docked devices advertise");
        expect("about", "TEXT: Detection is probabilistic, never");
        expect("about", "TEXT: No detection never means no");
        expect("about", "TEXT: Validation status: the field-");
        dump("ABOUT SCREEN");
        tap("Back");
        tap("Settings");
        expect("settings", "BUTTON: Axon Signal: OFF");
        expect("settings", "BUTTON: Quiet Notification: ON");
        expect("settings", "BUTTON: Notification Sound: OFF");
        expect("settings", "TEXT: Status: UNVALIDATED - the field-");
        dump("SETTINGS SCREEN");
        tap("Axon Signal: OFF");
        expect("settings-on", "TEXT: Axon Signal: On - validation pending");
        expect("settings-on", "BUTTON: Axon Signal: ON");
        dump("SETTINGS TOGGLED ON");
        // Engine assertions print their own PASS/FAIL lines; any
        // FAIL in them is counted by the caller's grep, and a Lua
        // error here fails the run outright.
        try (InputStream is = new FileInputStream(a[2])) {
            g.load(is, "@engine", "t", g).call();
        }
        tap("Back");
        tap("Alert Log");
        expect("log", "ITEM: Nov 13, 2025  Axon Signal Detected Nearby");
        dump("ALERT LOG AFTER ENGINE EVENTS");
        System.out.println(failures == 0
            ? "AXONWATCHCHECK UI: ALL PASS" : "AXONWATCHCHECK UI: FAILURES=" + failures);
        if (failures > 0) System.exit(1);
    }
}
