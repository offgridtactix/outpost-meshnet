import org.luaj.vm2.*;
import org.luaj.vm2.compiler.LuaC;
import org.luaj.vm2.lib.*;
import java.io.*;

/**
 * Render check for Flock Off's settings screen (0.9.59 units):
 * runs the real main.lua under the vendored LuaJ against stub
 * host namespaces (lua-units-stub.lua) and captures every
 * rendered text/button/field, so the exact strings a user sees
 * are asserted in metric and imperial — including a preset-cycle
 * tap, a custom-distance entry, and a mid-session units switch
 * (the physical radius must not move).
 *
 * Args: <main.lua> <stub.lua> <metric|imperial> <seedRadius|none>
 *       <fieldValue>
 * Prints RENDER 1 (boot), RENDER 2 (after the Change Alert
 * Distance tap), RENDER 3 (after the custom field entry),
 * RENDER 4 (after flipping UNITS and tapping Sound), with the
 * stored radius and the last registered radius_m per stage.
 */
public class LuaUnitsCheck {
    static Globals g;

    static void dump(String stage) {
        System.out.println("== " + stage + " ==");
        LuaTable cap = (LuaTable) g.get("CAP");
        for (int i = 1; i <= cap.length(); i++)
            System.out.println(cap.get(i).tojstring());
        LuaValue r = ((LuaTable) g.get("STORE")).get("radius");
        System.out.println("RADIUS: " + (r.isnil() ? "nil" : r.tojstring()));
        LuaValue reg = g.get("LASTREG");
        if (reg.istable())
            System.out.println("REGISTERED_RADIUS_M: " +
                ((LuaTable) reg).get("radius_m").tojstring());
        g.set("CAP", new LuaTable());
    }

    static void tap(String label) {
        LuaValue b = ((LuaTable) g.get("BUTTONS")).get(label);
        if (!b.isfunction()) {
            System.out.println("MISSING BUTTON: " + label);
            return;
        }
        b.call();
    }

    public static void main(String[] a) throws Exception {
        // The same library subset the real sandbox installs
        // (LuaHost.buildGlobals), so the script runs as shipped.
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
        String units = a[2];
        g.set("UNITS", LuaValue.valueOf(units));
        if (!a[3].equals("none"))
            g.set("SEED_RADIUS", LuaValue.valueOf(Double.parseDouble(a[3])));
        try (InputStream is = new FileInputStream(a[1])) {
            g.load(is, "@stub", "t", g).call();
        }
        try (InputStream is = new FileInputStream(a[0])) {
            g.load(is, "@flockoff", "t", g).call();
        }
        dump("RENDER 1");
        tap("Change Alert Distance");
        dump("RENDER 2");
        LuaValue f = ((LuaTable) g.get("FIELDS")).get("radius");
        if (f.isfunction()) f.call(LuaValue.valueOf(a[4]));
        else System.out.println("MISSING FIELD: radius");
        dump("RENDER 3");
        // Units switch mid-session: flip the reported units and
        // force a settings redraw via an unrelated toggle.
        g.set("UNITS", LuaValue.valueOf(
            units.equals("metric") ? "imperial" : "metric"));
        LuaTable buttons = (LuaTable) g.get("BUTTONS");
        LuaValue snd = buttons.get("Sound: ON");
        if (!snd.isfunction()) snd = buttons.get("Sound: OFF");
        if (snd.isfunction()) snd.call();
        else System.out.println("MISSING BUTTON: Sound toggle");
        dump("RENDER 4");
    }
}
