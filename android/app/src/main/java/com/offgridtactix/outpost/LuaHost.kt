package com.offgridtactix.outpost

import org.json.JSONArray
import org.json.JSONObject
import org.luaj.vm2.Globals
import org.luaj.vm2.LuaError
import org.luaj.vm2.LuaFunction
import org.luaj.vm2.LuaTable
import org.luaj.vm2.LuaValue
import org.luaj.vm2.compiler.LuaC
import org.luaj.vm2.lib.BaseLib
import org.luaj.vm2.lib.CoroutineLib
import org.luaj.vm2.lib.DebugLib
import org.luaj.vm2.lib.MathLib
import org.luaj.vm2.lib.OneArgFunction
import org.luaj.vm2.lib.PackageLib
import org.luaj.vm2.lib.StringLib
import org.luaj.vm2.lib.TableLib
import org.luaj.vm2.lib.TwoArgFunction
import org.luaj.vm2.lib.VarArgFunction
import org.luaj.vm2.lib.ZeroArgFunction
import org.luaj.vm2.Varargs
import org.luaj.vm2.LoadState
import java.io.File
import java.util.Calendar
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit
import kotlin.math.abs

/**
 * Expansion Apps runtime — Android host (docs/APPS.md Part 5/6).
 *
 * The Lua engine is LuaJ 3.0.1, vendored as Java sources under
 * org/luaj/vm2 (no binary dependency, no downloads). Each running app
 * gets ONE session: its own Globals built from the safe library subset
 * (base, package with no searchers, table, string, math, coroutine —
 * NO os, NO io, NO luajava), the code-loading globals removed, and the
 * frozen API v1 surface (ui/mesh/rf/pos/node/store/time/sensors/log)
 * bound to the app through [ExpHost].
 *
 * Containment, matching the deck host's contract:
 *  - every Lua invocation ("slice") runs on the session's single
 *    executor thread, so a Lua state is only ever touched by one
 *    thread (the deck guarantees the same);
 *  - an instruction-count hook (DebugLib count hook) enforces a
 *    per-slice instruction budget + wall-clock deadline + a thread
 *    allocation ceiling; a runaway slice dies with a LuaError;
 *  - crashes are counted per app (persisted by the store layer); the
 *    third strike disables the app until the user re-enables it;
 *  - store.* is a per-app JSON file with the spec's 256 KB quota.
 *
 * Known trim vs the deck host: LuaJ exposes no counting allocator, so
 * the memory ceiling is approximated by sampling the runner thread's
 * allocated bytes per slice (generous ceiling) rather than the deck's
 * exact 512 KB arena cap.
 */

/** Snapshot of one mesh node for the node.* API. */
data class ExpNode(val num: Long, val name: String, val short: String,
                   val snr: Double?, val lastHeardSec: Long,
                   val lat: Double?, val lon: Double?, val kind: String)

/** Position snapshot for the pos.* API. */
data class ExpPos(val lat: Double, val lon: Double, val altM: Double?,
                  val speedKmh: Double?, val course: Double?,
                  val sats: Int?, val fix: Boolean)

/** What the Lua host needs from the app around it. MainActivity implements. */
interface ExpHost {
    fun expMyNodeNum(): Long
    fun expNodes(): List<ExpNode>
    fun expNode(num: Long): ExpNode?
    /** (channel index, name, isPrivate) for channels 0..7 the radio has. */
    fun expRooms(): List<Triple<Int, String, Boolean>>
    /** mesh.send_chat backend. false = no link / send failed. */
    fun expSendChat(target: Long, text: String): Boolean
    /** mesh.ping backend: send a position request; [cb] fires with the
     *  round-trip ms, or null on the 12 s timeout. Feed callbacks for a
     *  replying packet are dispatched BEFORE [cb] (deck ordering). */
    fun expPing(target: Long, cb: (Int?) -> Unit)
    fun expPos(): ExpPos?
    fun expBattery(): Pair<Int?, Double?>?
    fun expEnv(): Pair<Double?, Double?>?
    fun expLog(appId: String, line: String)
    fun expToast(appId: String, msg: String)
    /** A slice committed a new frame — repaint if the app is on screen. */
    fun expFrameReady(appId: String)
    /** The app crashed (a slice died). [strikes] = persisted total. */
    fun expAppCrashed(appId: String, strikes: Int, msg: String)
    /** Strike 3: the app has been disabled; the session is stopping. */
    fun expAppDisabled(appId: String)
    /** ui.exit(): the app asks the host to close its screen (0.9.61;
     *  documented in APPS.md since the spec, registered only now). */
    fun expExitApp(appId: String)

    // ---- API 2: map layers + datapacks (ALPR spec §4.2 / §3.3) ----
    /** The app's declared map layers (manifest map_layers). */
    fun expMapLayers(appId: String): List<MapLayers.LayerDef>
    /** Set a layer's visibility; false = unknown layer. */
    fun expMapSetVisible(appId: String, layerId: String, on: Boolean): Boolean
    /** Replace an inline layer's points; null = ok, else the §4.2
     *  error string ("cap" / "datapack" / "layer"). */
    fun expMapSetPoints(appId: String, layerId: String,
                        points: List<MapLayers.PackPoint>): String?
    /** Open the map, centered on lat/lon when given. */
    fun expMapFocus(lat: Double?, lon: Double?)
    /** Catalog + on-disk state for one datapack family. */
    fun expMapDatapacks(appId: String, family: String): List<MapLayers.PackState>
    /** Download + verify + install a pack (host store path, §3.3);
     *  [cb] fires on an arbitrary thread with the outcome. */
    fun expMapDownloadPack(appId: String, packId: String,
                           cb: (Boolean, String?) -> Unit)
    /** Open the host pack-manager sheet for a family. */
    fun expMapOpenPacks(appId: String, family: String)
    /** Muted point ids for a layer (the host-owned mute store). */
    fun expMapMutes(appId: String, layerId: String): Set<String>
    fun expMapSetMuted(appId: String, layerId: String, pointId: String,
                       on: Boolean)
    fun expMapMarks(appId: String, layerId: String): List<MapLayers.Mark>
    /** File a mark at the fix (§13.3/D9): (mark id, null) on success,
     *  (null, "far") when no mapped camera is within 25 m. */
    fun expMapAddMark(appId: String, layerId: String, lat: Double,
                      lon: Double, note: String): Pair<String?, String?>
    fun expMapDelMark(appId: String, layerId: String, markId: String): Boolean
    /** The host share sheet — the ONLY way app data (marks export)
     *  leaves the device, and only on a user tap (§10/§12). */
    fun expMapShare(subject: String, text: String)
    /** The app's event log lines (v1a: mute/mark events, §10). */
    fun expMapLog(appId: String): List<MapLayers.LogLine>

    // ---- API 2: host proximity alerts (ALPR spec §6.3) ----
    /** Create/replace the app's proximity registration from its
     *  manifest declaration + the call's policy numbers. Null = ok,
     *  else the §6.3 error string ("permission" / "unsupported"). */
    fun expAlertRegister(appId: String, radiusM: Int,
                         headingGate: Boolean, minSpeedMs: Double,
                         cooldownS: Long, sound: Boolean): String?
    fun expAlertUnregister(appId: String)
    fun expAlertState(appId: String): AlprAlerts.StateView
    /** The mute store, resolved to the app's alert layer (§7.5) —
     *  the same store the map callout writes. */
    fun expAlertMutes(appId: String): Set<String>
    fun expAlertSetMuted(appId: String, pointId: String, on: Boolean)
    /** Send the user to this app's system settings page (the §6.4
     *  background-location flow's second half). */
    fun expAlertOpenSettings(appId: String)
}

/** One drawable/control element of a committed frame. Canvas ops draw in
 *  order on the virtual 320-wide canvas; Button/Field/List ops render
 *  as native controls below it, in order. */
sealed class LuaOp {
    data class Clear(val color: Int?) : LuaOp()
    data class TextOp(val x: Double, val y: Double, val str: String,
                      val size: Double?, val color: Int?,
                      val align: String? = null) : LuaOp()
    data class RectOp(val x: Double, val y: Double, val w: Double, val h: Double,
                      val color: Int?, val fill: Boolean) : LuaOp()
    data class LineOp(val x1: Double, val y1: Double, val x2: Double, val y2: Double,
                      val color: Int?) : LuaOp()
    data class CircleOp(val cx: Double, val cy: Double, val r: Double,
                        val color: Int?, val fill: Boolean) : LuaOp()
    data class ChartOp(val series: List<List<Double>>, val min: Double?,
                       val max: Double?, val fill: Boolean,
                       val dashedSecond: Boolean) : LuaOp()
    data class ListOp(val items: List<String>) : LuaOp()
    data class ButtonOp(val id: String, val label: String) : LuaOp()
    data class FieldOp(val id: String, val label: String, val value: String) : LuaOp()
}

/** A committed frame: canvas ops + title/status strings. */
data class LuaFrame(val ops: List<LuaOp>, val title: String, val status: String)

/**
 * The RF feed the expansion host synthesizes from live traffic (the
 * phone host has no radio stats API, so — exactly like the deck host's
 * estimator — airtime is estimated bytes*4+12 ms, the noise floor is
 * estimated per packet as rssi − snr, and channel utilization is the
 * trailing-60-second share of estimated airtime: a documented estimate,
 * which is what lets the Airtime app show real numbers instead of --).
 */
object ExpansionFeed {
    @Volatile var rxPackets = 0; private set
    @Volatile var rxAirtimeMs = 0L; private set
    @Volatile var lastSampleSnr: Double? = null; private set
    @Volatile var lastSampleRssi: Double? = null; private set
    @Volatile var noiseFloor: Double? = null; private set
    private val airWindow = ArrayDeque<Pair<Long, Long>>() // (epochMs, airMs) rx+tx
    private val sessions = mutableSetOf<LuaSession>()

    /** One retained RF event (0.9.37, Part 7) — everything
     *  rf.on_sample / rf.on_packet deliver, kept so a session that
     *  STARTS later can be brought up to date (see [replayTo]). */
    private data class FeedEvent(
        val tSec: Long, val from: Long, val type: String,
        val snr: Double?, val rssi: Double?, val hops: Int?,
        val bytes: Int, val airMs: Long)

    /** Session traffic history: the last [HISTORY_CAP] heard
     *  packets, ring-capped. Sessions exist only while their app's
     *  screen is open (created in openExpansionApp, stopped when
     *  it closes), so without retention every packet heard with no
     *  app open — the normal case — was lost to the apps: Signal
     *  Meter opened to "Pkts 0" and RF Monitor to "nothing heard
     *  yet" while this feed's own rf.stats() counter (process
     *  lifetime, below) read 1143. The API's contract (docs/APPS.md)
     *  accumulates session traffic host-side; the ring is that
     *  accumulation, and a starting session replays it through its
     *  own callbacks in arrival order. */
    private val history = ArrayDeque<FeedEvent>()
    private const val HISTORY_CAP = 400

    @Synchronized fun register(s: LuaSession) { sessions.add(s) }
    @Synchronized fun unregister(s: LuaSession) { sessions.remove(s) }
    @Synchronized private fun sessionSnapshot(): List<LuaSession> = sessions.toList()

    fun airMs(bytes: Int): Long = bytes * 4L + 12

    @Synchronized private fun pushAir(air: Long) {
        val now = System.currentTimeMillis()
        airWindow.addLast(now to air)
        while (airWindow.isNotEmpty() && now - airWindow.first().first > 60_000)
            airWindow.removeFirst()
    }

    /** Trailing-60 s channel utilization estimate, percent. */
    fun chanUtilPct(): Double {
        val now = System.currentTimeMillis()
        synchronized(this) {
            while (airWindow.isNotEmpty() && now - airWindow.first().first > 60_000)
                airWindow.removeFirst()
            return airWindow.sumOf { it.second } / 600.0
        }
    }

    /** Called by RadioLink for every packet the app originates. */
    fun noteTx(bytes: Int) { pushAir(airMs(bytes)) }

    /** Called by MainActivity for every packet the radio hands up:
     *  feeds rf.on_sample / rf.on_packet of every running session,
     *  and retains the event in the session history (Part 7) so a
     *  session opened later still accumulates what was heard. */
    fun noteRx(pkt: Proto.RxPacket, rawBytes: Int, type: String) {
        rxPackets++
        val air = airMs(rawBytes)
        rxAirtimeMs += air
        pushAir(air)
        val snr = pkt.rxSnr?.toDouble()
        val rssi = pkt.rxRssi?.toDouble()
        if (snr != null) lastSampleSnr = snr
        if (rssi != null) lastSampleRssi = rssi
        if (snr != null && rssi != null) {
            val n = rssi - snr
            noiseFloor = noiseFloor?.let { it * 0.8 + n * 0.2 } ?: n
        }
        val nowSec = System.currentTimeMillis() / 1000
        synchronized(history) {
            history.addLast(FeedEvent(nowSec, pkt.from, type, snr, rssi,
                pkt.hopsAway, rawBytes, air))
            while (history.size > HISTORY_CAP) history.removeFirst()
        }
        val ss = sessionSnapshot()
        if (ss.isEmpty()) return
        for (s in ss) {
            if (snr != null || rssi != null)
                s.enqueueSample(nowSec, snr, rssi,
                    if (snr != null && rssi != null) rssi - snr else null)
            s.enqueuePacket(pkt.from, type, snr, rssi, pkt.hopsAway, rawBytes, air)
        }
    }

    /** The rolling per-packet SNR series (0.9.71): the last [max]
     *  retained history events that carried an SNR, in arrival
     *  order — exactly the series a Signal Meter session builds
     *  from its replayed + live rf.on_sample callbacks (same ring,
     *  same events), so the Home signal widget's chart and the
     *  app's chart are one data set and can never disagree. */
    fun snrHistory(max: Int = 90): List<Double> =
        synchronized(history) { history.mapNotNull { it.snr }.takeLast(max) }

    /** Session peak SNR (0.9.71): the max SNR over the retained
     *  history ring — the same value a freshly opened Signal Meter
     *  session computes from its replay (its peak starts from the
     *  replayed packets). Feeds the Home widget's peak-hold tick. */
    fun peakSnr(): Double? =
        synchronized(history) { history.mapNotNull { it.snr }.maxOrNull() }

    /** Bring a just-started session up to date (0.9.37, Part 7):
     *  replay the retained RF history through the session's own
     *  sample/packet callbacks, in arrival order, exactly as if it
     *  had been running all along. RF events ONLY — chat and
     *  position events are never replayed (an app must not greet or
     *  re-act on stale messages). Called from LuaSession.start()
     *  after the app's main chunk has run, so its callbacks are
     *  registered; delivery rides the session's own slices, so
     *  replayed and live events can never interleave out of order
     *  (live arrivals after this snapshot enqueue after these). */
    fun replayTo(s: LuaSession) {
        val snap: List<FeedEvent> = synchronized(history) { history.toList() }
        for (e in snap) {
            if (e.snr != null || e.rssi != null)
                s.enqueueSample(e.tSec, e.snr, e.rssi,
                    if (e.snr != null && e.rssi != null) e.rssi - e.snr else null)
            s.enqueuePacket(e.from, e.type, e.snr, e.rssi, e.hops, e.bytes, e.airMs)
        }
    }

    /** A received chat (channel or DM) for mesh.on_chat subscribers. */
    fun noteChat(from: Long, room: Int?, text: String) {
        for (s in sessionSnapshot()) s.enqueueChat(from, room, text)
    }
}

/** One running expansion app. All Lua runs on [exec]; frames commit to
 *  [frame] and the host is told via ExpHost.expFrameReady. */
class LuaSession(
    val app: InstalledApp,
    private val host: ExpHost,
    private val storeFile: File
) {
    companion object {
        /** Sandbox API level (APPS.md Part 11). 2 = API 1 + the map
         *  namespace for `map-layer` apps (ALPR spec §4). Apps whose
         *  api.min exceeds this are refused cleanly at install and
         *  badged "Needs a newer Outpost" in the store. */
        const val API_LEVEL = 2
        const val SLICE_INSTRUCTION_BUDGET = 3_000_000L
        const val HOOK_GRANULARITY = 4096
        const val SLICE_WALL_MS = 3_000L
        const val SLICE_ALLOC_CEILING = 128L * 1024 * 1024
        const val VIRTUAL_W = 320
    }

    @Volatile var running = false; private set
    @Volatile var frame: LuaFrame = LuaFrame(emptyList(), app.name, "")
        private set
    /** Virtual canvas height — the deck is 320x240; a phone is tall,
     *  so the host sets this from the real view aspect (clamped). */
    @Volatile var virtualH: Int = 400

    private val exec = Executors.newSingleThreadExecutor { r ->
        Thread(r, "lua-${app.id}").apply { isDaemon = true }
    }
    private var sched: ScheduledExecutorService? = null
    // Timer handles (0.9.61): APPS.md has always promised
    // time.every/after RETURN a timer that time.cancel can kill,
    // but the futures used to be discarded. They live here, keyed
    // by the numeric handle handed to Lua; cleared on stop().
    private val timerSeq = java.util.concurrent.atomic.AtomicInteger(0)
    private val timerFutures =
        java.util.concurrent.ConcurrentHashMap<Int, ScheduledFuture<*>>()
    private lateinit var globals: Globals

    // ---- current frame under construction (executor thread only) ----
    private val ops = mutableListOf<LuaOp>()
    private var frameTitle = app.name
    private var frameStatus = ""
    private val buttonCbs = mutableMapOf<String, LuaFunction>()
    private val fieldCbs = mutableMapOf<String, LuaFunction>()
    @Volatile private var frameButtons: Map<String, LuaFunction> = emptyMap()
    @Volatile private var frameFields: Map<String, LuaFunction> = emptyMap()
    @Volatile private var frameListCb: LuaFunction? = null
    @Volatile private var frameBallCb: LuaFunction? = null
    @Volatile private var frameTapCb: LuaFunction? = null
    @Volatile private var frameKeyCb: LuaFunction? = null
    private var listCb: LuaFunction? = null
    private var ballCb: LuaFunction? = null
    private var tapCb: LuaFunction? = null
    private var keyCb: LuaFunction? = null

    // ---- event subscribers (assigned by the app) ----
    @Volatile private var sampleCb: LuaFunction? = null
    @Volatile private var packetCb: LuaFunction? = null
    @Volatile private var chatCb: LuaFunction? = null
    @Volatile private var posCb: LuaFunction? = null
    /** API 2: map.on_callout subscribers, per layer id (§4.2). Like
     *  the other event subscribers these persist across frames —
     *  ui.clear does not drop them. */
    private val calloutCbs = mutableMapOf<String, LuaFunction>()
    /** API 2 (0.9.56): map.on_packs_changed subscriber — fired by
     *  the host when this app's datapack state changes (a download,
     *  update, or delete completed, whichever surface initiated
     *  it), so screens that display pack state can re-render
     *  instead of sitting on the text they drew before the change.
     *  Persists across frames like the other subscribers. */
    @Volatile private var packsChangedCb: LuaFunction? = null
    /** API 2 (0.9.58): alert.on_alert subscriber — a delivery
     *  receipt for fired proximity alerts (§6.1), never the alert
     *  path itself: the host posts the notification natively and
     *  this only lets the app keep its log screen current. */
    @Volatile private var alertCb: LuaFunction? = null

    // ---- store cache ----
    private val storeData = JSONObject()

    // ---- send_chat token bucket (deck: burst 3, refill 1 / 5 s) ----
    private var chatTokens = 3
    private var chatLastRefill = System.currentTimeMillis()

    // ---- ping state (one in flight; second completes immediately) ----
    @Volatile private var pingInFlight = false

    // ---- slice containment ----
    private var sliceInstr = 0L
    private var sliceDeadline = 0L
    private var sliceAllocBase = 0L

    private val budgetHook = object : ZeroArgFunction() {
        override fun call(): LuaValue {
            sliceInstr += HOOK_GRANULARITY
            if (sliceInstr > SLICE_INSTRUCTION_BUDGET)
                throw LuaError("instruction budget exceeded (app is doing too much in one step)")
            if (System.currentTimeMillis() > sliceDeadline)
                throw LuaError("time budget exceeded")
            val alloc = android.os.Debug.getThreadAllocSize().toLong() - sliceAllocBase
            if (alloc > SLICE_ALLOC_CEILING)
                throw LuaError("memory budget exceeded")
            return NIL
        }
    }

    // ================= lifecycle =================

    fun start() {
        if (running) return
        running = true
        ExpansionFeed.register(this)
        // Proximity-alert receipts (§6.1): fired alerts reach this
        // session's alert.on_alert while it runs; with no session
        // running they queue in AlprAlerts and drain on subscribe.
        AlprAlerts.bindSession(app.id) { ev -> fireAlert(ev) }
        loadStore()
        sched = Executors.newSingleThreadScheduledExecutor { r ->
            Thread(r, "lua-${app.id}-timer").apply { isDaemon = true }
        }
        exec.execute {
            try {
                globals = buildGlobals()
                // Arm the instruction hook ON the executor thread —
                // LuaJ thread state is per-thread, and every slice runs
                // here. The debug table itself is hidden right after.
                runSlice {
                    globals.load(
                        "debug.sethook(__outpost_hook, '', $HOOK_GRANULARITY)", "=hook").call()
                }
                globals.set("debug", LuaValue.NIL)
                globals.set("__outpost_hook", LuaValue.NIL)
                val src = File(app.dir, "main.lua").readText(Charsets.UTF_8)
                runSlice { globals.load(src, "@${app.id}").call() }
                commitFrame()
                // 0.9.37 (Part 7): the main chunk has run, so the
                // app's callbacks exist — replay the retained RF
                // history so its accumulators (packets, talkers)
                // cover the whole session, not just the minutes
                // its screen happens to be open.
                ExpansionFeed.replayTo(this@LuaSession)
            } catch (e: Throwable) {
                onCrash(e)
            }
        }
    }

    fun stop() {
        if (!running) return
        running = false
        ExpansionFeed.unregister(this)
        AlprAlerts.unbindSession(app.id)
        try { sched?.shutdownNow() } catch (_: Exception) {}
        sched = null
        timerFutures.clear()
        try { exec.shutdownNow() } catch (_: Exception) {}
    }

    private fun onCrash(e: Throwable) {
        val msg = (e.message ?: e.javaClass.simpleName).lineSequence().firstOrNull() ?: "error"
        host.expLog(app.id, "CRASH: $msg")
        val strikes = ExpansionStore.noteCrash(app.id)
        host.expAppCrashed(app.id, strikes, msg)
        if (strikes >= 3) {
            ExpansionStore.setEnabled(app.id, false)
            host.expAppDisabled(app.id)
            stop()
        }
    }

    /** Run one slice with fresh containment counters. LuaErrors and
     *  hook aborts land in onCrash (executor-thread callers use
     *  [sliceGuarded] which wraps this). */
    private fun runSlice(block: () -> Unit) {
        sliceInstr = 0
        sliceDeadline = System.currentTimeMillis() + SLICE_WALL_MS
        sliceAllocBase = android.os.Debug.getThreadAllocSize().toLong()
        block()
    }

    private fun sliceGuarded(block: () -> Unit) {
        if (!running) return
        exec.execute {
            if (!running) return@execute
            try { runSlice(block); commitFrame() }
            catch (e: Throwable) { onCrash(e) }
        }
    }

    private fun commitFrame() {
        frameButtons = HashMap(buttonCbs)
        frameFields = HashMap(fieldCbs)
        frameListCb = listCb; frameBallCb = ballCb
        frameTapCb = tapCb; frameKeyCb = keyCb
        frame = LuaFrame(ops.toList(), frameTitle, frameStatus)
        host.expFrameReady(app.id)
    }

    // ================= host → session events =================

    fun enqueueSample(tSec: Long, snr: Double?, rssi: Double?, noise: Double?) {
        val cb = sampleCb ?: return
        sliceGuarded {
            val t = LuaTable()
            t.set("t", LuaValue.valueOf(tSec.toDouble()))
            if (snr != null) t.set("snr", LuaValue.valueOf(snr))
            if (rssi != null) t.set("rssi", LuaValue.valueOf(rssi))
            if (noise != null) t.set("noise", LuaValue.valueOf(noise))
            cb.call(t)
        }
    }

    fun enqueuePacket(from: Long, type: String, snr: Double?, rssi: Double?,
                      hops: Int?, bytes: Int, airMs: Long) {
        val cb = packetCb ?: return
        sliceGuarded {
            val t = LuaTable()
            t.set("from", LuaValue.valueOf(from.toDouble()))
            t.set("type", LuaValue.valueOf(type))
            if (snr != null) t.set("snr", LuaValue.valueOf(snr))
            if (rssi != null) t.set("rssi", LuaValue.valueOf(rssi))
            t.set("hops", LuaValue.valueOf((hops ?: 0).coerceAtLeast(0)))
            t.set("bytes", LuaValue.valueOf(bytes))
            t.set("air_ms", LuaValue.valueOf(airMs.toDouble()))
            cb.call(t)
        }
    }

    fun enqueueChat(from: Long, room: Int?, text: String) {
        val cb = chatCb ?: return
        sliceGuarded {
            val t = LuaTable()
            t.set("from", LuaValue.valueOf(from.toDouble()))
            if (room != null) t.set("room", LuaValue.valueOf(room))
            else t.set("dm", LuaValue.TRUE)
            t.set("text", LuaValue.valueOf(text))
            t.set("time", LuaValue.valueOf(System.currentTimeMillis() / 1000.0))
            cb.call(t)
        }
    }

    fun enqueuePosUpdate() {
        val cb = posCb ?: return
        sliceGuarded { cb.call(posTable() ?: LuaValue.NIL) }
    }

    /** A map callout action fired (host map UI, §5.4): delivers
     *  {point_id=, action=} to the app's map.on_callout subscriber
     *  for that layer, on the session thread like every event. */
    fun fireMapCallout(layerId: String, pointId: String, action: String) {
        val cb = synchronized(calloutCbs) { calloutCbs[layerId] } ?: return
        sliceGuarded {
            val t = LuaTable()
            t.set("point_id", LuaValue.valueOf(pointId))
            t.set("action", LuaValue.valueOf(action))
            cb.call(t)
        }
    }

    /** The host changed this app's datapack state (0.9.56): delivers
     *  a no-argument nudge to the app's map.on_packs_changed
     *  subscriber, on the session thread like every event. The app
     *  re-reads map.datapacks() itself — the event carries no state,
     *  so it can never be stale. */
    fun firePacksChanged() {
        val cb = packsChangedCb ?: return
        sliceGuarded { cb.call() }
    }

    /** A proximity alert fired for this app (host-mediated, §6.1):
     *  delivers {point_id=, dist_m=, t=, count=} to the app's
     *  alert.on_alert subscriber, on the session thread like every
     *  event. The notification itself was already posted natively —
     *  this is the log-keeping receipt. */
    fun fireAlert(ev: AlprAlerts.AlertEvent) {
        val cb = alertCb ?: return
        sliceGuarded {
            val t = LuaTable()
            t.set("point_id", LuaValue.valueOf(ev.pointId))
            t.set("dist_m", LuaValue.valueOf(ev.distM))
            t.set("t", LuaValue.valueOf(ev.t / 1000.0))
            t.set("count", LuaValue.valueOf(ev.count))
            cb.call(t)
        }
    }

    // ---- UI events (from the app screen) ----
    fun pressButton(id: String) {
        val cb = frameButtons[id] ?: return
        sliceGuarded { cb.call() }
    }

    fun submitField(id: String, value: String) {
        val cb = frameFields[id] ?: return
        sliceGuarded { cb.call(LuaValue.valueOf(value)) }
    }

    fun selectListItem(idxZeroBased: Int) {
        val cb = frameListCb ?: return
        sliceGuarded { cb.call(LuaValue.valueOf(idxZeroBased + 1)) }
    }

    fun ball(dx: Int, dy: Int = 0) {
        val cb = frameBallCb ?: return
        // The deck calls on_ball(dx, dy); handlers written against one
        // argument simply ignore the second.
        sliceGuarded {
            cb.call(LuaValue.valueOf(dx), LuaValue.valueOf(dy))
        }
    }

    /** True when the app's current frame registered a key handler —
     *  the activity uses it to decide whether a hardware key (Back
     *  included) belongs to the app or to the app's own navigation. */
    fun hasKeyHandler(): Boolean = frameKeyCb != null

    /** True when the current frame registered any canvas input handler. */
    fun hasBallHandler(): Boolean = frameBallCb != null

    fun tap(x: Int, y: Int) {
        val cb = frameTapCb ?: return
        sliceGuarded { cb.call(LuaValue.valueOf(x), LuaValue.valueOf(y)) }
    }

    fun key(k: String) {
        val cb = frameKeyCb ?: return
        sliceGuarded { cb.call(LuaValue.valueOf(k)) }
    }

    // ================= store =================

    private fun loadStore() {
        val stale = mutableListOf<String>()
        val kit = storeData.keys()
        while (kit.hasNext()) stale.add(kit.next())
        for (k in stale) storeData.remove(k)
        try {
            if (storeFile.exists()) {
                val src = JSONObject(storeFile.readText(Charsets.UTF_8))
                val keys = src.keys()
                while (keys.hasNext()) { val k = keys.next(); storeData.put(k, src.get(k)) }
            }
        } catch (_: Exception) {}
    }

    private fun persistStore() {
        try {
            storeFile.parentFile?.mkdirs()
            storeFile.writeText(storeData.toString(), Charsets.UTF_8)
        } catch (e: Exception) { host.expLog(app.id, "store write failed: ${e.message}") }
    }

    private fun jsonToLua(v: Any?): LuaValue = when (v) {
        null, JSONObject.NULL -> LuaValue.NIL
        is String -> LuaValue.valueOf(v)
        is Boolean -> LuaValue.valueOf(v)
        is Number -> LuaValue.valueOf(v.toDouble())
        is JSONObject -> {
            val t = LuaTable()
            val keys = v.keys()
            while (keys.hasNext()) { val k = keys.next(); t.set(k, jsonToLua(v.get(k))) }
            t
        }
        is JSONArray -> {
            val t = LuaTable()
            for (i in 0 until v.length()) t.set(i + 1, jsonToLua(v.get(i)))
            t
        }
        else -> LuaValue.NIL
    }

    private fun luaToJson(v: LuaValue, depth: Int = 0): Any {
        if (depth > 4) return JSONObject.NULL
        return when {
            v.isnil() -> JSONObject.NULL
            v.isboolean() -> v.toboolean()
            v.isnumber() -> v.todouble()
            v.isstring() -> v.tojstring()
            v.istable() -> {
                val t = v.checktable()
                val o = JSONObject()
                var k = t.next(LuaValue.NIL)
                while (!k.arg1().isnil()) {
                    o.put(k.arg1().tojstring(), luaToJson(k.arg(2), depth + 1))
                    k = t.next(k.arg1())
                }
                o
            }
            else -> JSONObject.NULL
        }
    }

    // ================= globals / API =================

    private fun parseColor(s: String?): Int? {
        if (s == null) return null
        val v = s.trim().lowercase()
        return when (v) {
            "amber", "brand" -> 0xFFFFB300.toInt()
            "green" -> 0xFF7CFC00.toInt()
            "red" -> 0xFFE53935.toInt()
            "white" -> 0xFFFFFFFF.toInt()
            "black" -> 0xFF000000.toInt()
            "grey", "gray", "dim" -> 0xFF9E9E9E.toInt()
            "cyan" -> 0xFF4DD0E1.toInt()
            else -> try {
                if (v.startsWith("#") && v.length == 7)
                    (0xFF000000 or v.substring(1).toLong(16)).toInt()
                else null
            } catch (_: Exception) { null }
        }
    }

    private fun num(v: LuaValue, def: Double = 0.0): Double =
        if (v.isnumber()) v.todouble() else def

    /** Great-circle distance in meters (pos.distance_m). */
    private fun haversineM(lat1: Double, lon1: Double,
                           lat2: Double, lon2: Double): Double {
        val dLat = Math.toRadians(lat2 - lat1)
        val dLon = Math.toRadians(lon2 - lon1)
        val sLat = Math.sin(dLat / 2); val sLon = Math.sin(dLon / 2)
        val a = sLat * sLat + Math.cos(Math.toRadians(lat1)) *
            Math.cos(Math.toRadians(lat2)) * sLon * sLon
        return 2 * 6371000.0 * Math.asin(Math.sqrt(a.coerceIn(0.0, 1.0)))
    }

    /** Initial great-circle bearing, degrees 0..360 (pos.bearing_to). */
    private fun initialBearingDeg(lat1: Double, lon1: Double,
                                  lat2: Double, lon2: Double): Double {
        val dLon = Math.toRadians(lon2 - lon1)
        val y = Math.sin(dLon) * Math.cos(Math.toRadians(lat2))
        val x = Math.cos(Math.toRadians(lat1)) * Math.sin(Math.toRadians(lat2)) -
            Math.sin(Math.toRadians(lat1)) * Math.cos(Math.toRadians(lat2)) *
            Math.cos(dLon)
        return (Math.toDegrees(Math.atan2(y, x)) + 360.0) % 360.0
    }

    private fun posTable(): LuaTable? {
        val p = host.expPos() ?: return null
        val t = LuaTable()
        t.set("lat", LuaValue.valueOf(p.lat))
        t.set("lon", LuaValue.valueOf(p.lon))
        if (p.altM != null) t.set("alt_m", LuaValue.valueOf(p.altM))
        if (p.speedKmh != null) t.set("speed_kmh", LuaValue.valueOf(p.speedKmh))
        if (p.course != null) t.set("course", LuaValue.valueOf(p.course))
        if (p.sats != null) t.set("sats", LuaValue.valueOf(p.sats))
        t.set("fix", LuaValue.valueOf(p.fix))
        return t
    }

    private fun nodeTable(n: ExpNode): LuaTable {
        val t = LuaTable()
        t.set("num", LuaValue.valueOf(n.num.toDouble()))
        t.set("name", LuaValue.valueOf(n.name))
        t.set("short", LuaValue.valueOf(n.short))
        if (n.snr != null) t.set("snr", LuaValue.valueOf(n.snr))
        t.set("last_heard", LuaValue.valueOf(n.lastHeardSec.toDouble()))
        if (n.lat != null) t.set("lat", LuaValue.valueOf(n.lat))
        if (n.lon != null) t.set("lon", LuaValue.valueOf(n.lon))
        t.set("kind", LuaValue.valueOf(n.kind))
        return t
    }

    private fun buildGlobals(): Globals {
        val g = Globals()
        g.load(BaseLib())
        g.load(PackageLib())
        g.load(TableLib())
        g.load(StringLib())
        g.load(MathLib())
        g.load(CoroutineLib())
        g.load(DebugLib())
        LoadState.install(g)
        LuaC.install(g)
        // No code loading, no dynamic code, no module search (spec 2/5.3).
        g.set("load", LuaValue.NIL); g.set("loadstring", LuaValue.NIL)
        g.set("loadfile", LuaValue.NIL); g.set("dofile", LuaValue.NIL)
        g.set("require", LuaValue.NIL)
        try {
            val pkg = g.get("package")
            if (pkg.istable()) {
                pkg.set("searchers", LuaTable())
                pkg.set("loaders", LuaTable())
                pkg.set("preload", LuaTable())
                pkg.set("loaded", LuaTable())
                pkg.set("path", LuaValue.valueOf(""))
                pkg.set("cpath", LuaValue.valueOf(""))
            }
        } catch (_: Exception) {}
        g.set("OUTPOST_API", LuaValue.valueOf(API_LEVEL))
        g.set("__outpost_hook", budgetHook)
        g.set("print", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                val sb = StringBuilder()
                for (i in 1..args.narg()) {
                    if (i > 1) sb.append(" ")
                    sb.append(args.arg(i).tojstring())
                }
                host.expLog(app.id, sb.toString())
                return NONE
            }
        })

        // ---------- ui ----------
        val ui = LuaTable()
        ui.set("clear", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                ops.clear(); buttonCbs.clear(); fieldCbs.clear()
                listCb = null; ballCb = null; tapCb = null; keyCb = null
                val c = if (args.narg() >= 1 && args.arg(1).isstring())
                    parseColor(args.arg(1).tojstring()) else null
                ops.add(LuaOp.Clear(c))
                return NONE
            }
        })
        ui.set("title", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue { frameTitle = a.tojstring(); return NIL }
        })
        ui.set("status", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue { frameStatus = a.tojstring(); return NIL }
        })
        ui.set("toast", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue { host.expToast(app.id, a.tojstring()); return NIL }
        })
        ui.set("text", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                var size: Double? = null; var color: Int? = null
                var align: String? = null
                if (args.narg() >= 4 && args.arg(4).istable()) {
                    val o = args.arg(4)
                    if (o.get("size").isnumber()) size = o.get("size").todouble()
                    if (o.get("color").isstring()) color = parseColor(o.get("color").tojstring())
                    // {align=} (0.9.61): documented since the spec,
                    // parsed only now — "left" (default) / "center" /
                    // "right"; the canvas renderer anchors x per it.
                    if (o.get("align").isstring()) align = o.get("align").tojstring()
                }
                ops.add(LuaOp.TextOp(num(args.arg(1)), num(args.arg(2)),
                    args.arg(3).tojstring(), size, color, align))
                return NONE
            }
        })
        ui.set("exit", object : ZeroArgFunction() {
            override fun call(): LuaValue { host.expExitApp(app.id); return NIL }
        })
        ui.set("rect", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                var color: Int? = null; var fill = false
                if (args.narg() >= 5 && args.arg(5).istable()) {
                    val o = args.arg(5)
                    if (o.get("color").isstring()) color = parseColor(o.get("color").tojstring())
                    fill = o.get("fill").toboolean()
                }
                ops.add(LuaOp.RectOp(num(args.arg(1)), num(args.arg(2)),
                    num(args.arg(3)), num(args.arg(4)), color, fill))
                return NONE
            }
        })
        ui.set("line", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                var color: Int? = null
                if (args.narg() >= 5 && args.arg(5).istable()) {
                    val o = args.arg(5)
                    if (o.get("color").isstring()) color = parseColor(o.get("color").tojstring())
                }
                ops.add(LuaOp.LineOp(num(args.arg(1)), num(args.arg(2)),
                    num(args.arg(3)), num(args.arg(4)), color))
                return NONE
            }
        })
        ui.set("circle", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                var color: Int? = null; var fill = false
                if (args.narg() >= 4 && args.arg(4).istable()) {
                    val o = args.arg(4)
                    if (o.get("color").isstring()) color = parseColor(o.get("color").tojstring())
                    fill = o.get("fill").toboolean()
                }
                ops.add(LuaOp.CircleOp(num(args.arg(1)), num(args.arg(2)),
                    num(args.arg(3)), color, fill))
                return NONE
            }
        })
        ui.set("chart", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                val series = mutableListOf<List<Double>>()
                if (args.narg() >= 1 && args.arg(1).istable()) {
                    val st = args.arg(1).checktable()
                    for (si in 1..st.length()) {
                        val row = st.get(si)
                        if (!row.istable()) continue
                        val rt = row.checktable()
                        val pts = mutableListOf<Double>()
                        val total = rt.length()
                        val stride = if (total > 96) (total + 95) / 96 else 1
                        var i = 1
                        while (i <= total) {
                            val v = rt.get(i)
                            if (v.isnumber()) pts.add(v.todouble())
                            i += stride
                        }
                        series.add(pts)
                    }
                }
                var mn: Double? = null; var mx: Double? = null
                var fill = false; var dashed2 = false
                if (args.narg() >= 2 && args.arg(2).istable()) {
                    val o = args.arg(2)
                    if (o.get("min").isnumber()) mn = o.get("min").todouble()
                    if (o.get("max").isnumber()) mx = o.get("max").todouble()
                    fill = o.get("fill").toboolean()
                    dashed2 = o.get("dashed2").toboolean()
                }
                ops.add(LuaOp.ChartOp(series, mn, mx, fill, dashed2))
                return NONE
            }
        })
        ui.set("list", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                val items = mutableListOf<String>()
                if (args.narg() >= 1 && args.arg(1).istable()) {
                    val t = args.arg(1).checktable()
                    val n = minOf(t.length(), 48)
                    for (i in 1..n) items.add(t.get(i).tojstring())
                }
                // Two call forms (spec, docs/APPS.md): the SPEC form
                // ui.list(items, { on_select = fn }) — what the deck
                // host takes and what the catalog apps are written
                // against — and the legacy positional form
                // ui.list(items, fn). Before 0.9.60 the Android host
                // only understood the positional form, so spec-form
                // lists rendered but registered NO callback and row
                // taps did nothing (the ui.button defect class, fixed
                // for buttons in 0.9.14; lists never got the fix).
                if (args.narg() >= 2 && args.arg(2).isfunction())
                    listCb = args.arg(2) as LuaFunction
                else if (args.narg() >= 2 && args.arg(2).istable()) {
                    val cb = args.arg(2).get("on_select")
                    if (cb.isfunction()) listCb = cb as LuaFunction
                }
                ops.add(LuaOp.ListOp(items))
                return NONE
            }
        })
        ui.set("button", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                // Two call forms (spec, docs/APPS.md): the SPEC form
                // ui.button(label, { on_tap = fn }) — what the deck host
                // takes and what the catalog apps are written against —
                // and the legacy positional form ui.button(id, label, fn).
                // Before 0.9.14 the Android host only understood the
                // positional form, so spec-form buttons rendered but
                // registered NO callback and taps did nothing.
                if (args.narg() >= 2 && args.arg(2).istable()) {
                    val label = args.arg(1).tojstring()
                    val cb = args.arg(2).get("on_tap")
                    // Internal id: the label, made unique within the
                    // frame (a screen may repeat a label).
                    var id = "spec:$label"
                    var k = 2
                    while (buttonCbs.containsKey(id)) { id = "spec:$label#${k++}" }
                    if (cb.isfunction()) buttonCbs[id] = cb as LuaFunction
                    ops.add(LuaOp.ButtonOp(id, label))
                    return NONE
                }
                val id = args.arg(1).tojstring()
                val label = if (args.narg() >= 2) args.arg(2).tojstring() else id
                if (args.narg() >= 3 && args.arg(3).isfunction())
                    buttonCbs[id] = args.arg(3) as LuaFunction
                ops.add(LuaOp.ButtonOp(id, label))
                return NONE
            }
        })
        ui.set("field", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                // Two call forms (spec, docs/APPS.md): the SPEC form
                // ui.field(label, value, { on_submit = fn }) — what
                // the deck host takes — and the legacy positional
                // form ui.field(id, label, value, fn). Before 0.9.60
                // the Android host only understood the positional
                // form, so a spec-form field rendered with a mangled
                // label/value and registered NO callback (the
                // ui.button/ui.list defect class). The forms are told
                // apart by the third argument: a table is the spec
                // form's options, a string is the positional value.
                if (args.narg() >= 3 && args.arg(3).istable()) {
                    val label = args.arg(1).tojstring()
                    val value = if (args.narg() >= 2)
                        args.arg(2).tojstring() else ""
                    val cb = args.arg(3).get("on_submit")
                    // Internal id: the label, made unique within the
                    // frame (same scheme as spec-form buttons).
                    var id = "spec:$label"
                    var k = 2
                    while (fieldCbs.containsKey(id)) { id = "spec:$label#${k++}" }
                    if (cb.isfunction()) fieldCbs[id] = cb as LuaFunction
                    ops.add(LuaOp.FieldOp(id, label, value))
                    return NONE
                }
                val id = args.arg(1).tojstring()
                val label = if (args.narg() >= 2) args.arg(2).tojstring() else id
                val value = if (args.narg() >= 3) args.arg(3).tojstring() else ""
                if (args.narg() >= 4 && args.arg(4).isfunction())
                    fieldCbs[id] = args.arg(4) as LuaFunction
                ops.add(LuaOp.FieldOp(id, label, value))
                return NONE
            }
        })
        ui.set("size", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs =
                LuaValue.varargsOf(arrayOf(
                    LuaValue.valueOf(VIRTUAL_W), LuaValue.valueOf(virtualH)))
        })
        ui.set("on_tap", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                tapCb = if (a.isfunction()) a as LuaFunction else null; return NIL }
        })
        ui.set("on_ball", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                ballCb = if (a.isfunction()) a as LuaFunction else null; return NIL }
        })
        ui.set("on_key", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                keyCb = if (a.isfunction()) a as LuaFunction else null; return NIL }
        })
        g.set("ui", ui)

        // ---------- mesh ----------
        val mesh = LuaTable()
        mesh.set("me", object : ZeroArgFunction() {
            override fun call(): LuaValue = LuaValue.valueOf(host.expMyNodeNum().toDouble())
        })
        mesh.set("rooms", object : ZeroArgFunction() {
            override fun call(): LuaValue {
                val t = LuaTable()
                var i = 1
                for ((idx, name, priv) in host.expRooms().sortedBy { it.first }) {
                    val r = LuaTable()
                    r.set("index", LuaValue.valueOf(idx))
                    r.set("name", LuaValue.valueOf(name))
                    r.set("private", LuaValue.valueOf(priv))
                    t.set(i++, r)
                }
                return t
            }
        })
        mesh.set("send_chat", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                val a1 = args.arg(1); val a2 = args.arg(2)
                val now = System.currentTimeMillis()
                val refill = (now - chatLastRefill) / 5000
                if (refill > 0) {
                    chatTokens = minOf(3, chatTokens + refill.toInt())
                    chatLastRefill += refill * 5000
                }
                if (chatTokens <= 0)
                    return LuaValue.varargsOf(arrayOf(LuaValue.NIL, LuaValue.valueOf("rate")))
                val target = if (a1.isnumber()) a1.tolong() else 0L
                // 0.9.23: no silent cut — the host splits long chat
                // into ordered parts; only past a hard ceiling does
                // the bridge refuse, and the app SEES the refusal.
                val chatText = a2.tojstring()
                if (chatText.length > 2000)
                    return LuaValue.varargsOf(arrayOf(LuaValue.NIL, LuaValue.valueOf("toolong")))
                val ok = host.expSendChat(target, chatText)
                if (!ok) return LuaValue.varargsOf(arrayOf(LuaValue.NIL, LuaValue.valueOf("send")))
                chatTokens--
                return LuaValue.TRUE
            }
        })
        mesh.set("ping", object : TwoArgFunction() {
            override fun call(a1: LuaValue, a2: LuaValue): LuaValue {
                val cb = if (a2.isfunction()) a2 as LuaFunction else null
                val target = if (a1.isnumber()) a1.tolong() else 0L
                if (cb == null || target == 0L) return NIL
                if (pingInFlight) {
                    sliceLater { cb.call(LuaTable()) } // deck: immediate {}
                    return NIL
                }
                pingInFlight = true
                host.expPing(target) { ms ->
                    pingInFlight = false
                    sliceGuarded {
                        val t = LuaTable()
                        if (ms != null) t.set("ms", LuaValue.valueOf(ms))
                        cb.call(t)
                    }
                }
                return NIL
            }
        })
        mesh.set("on_chat", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                chatCb = if (a.isfunction()) a as LuaFunction else null; return NIL }
        })
        g.set("mesh", mesh)

        // ---------- rf ----------
        val rf = LuaTable()
        rf.set("on_sample", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                sampleCb = if (a.isfunction()) a as LuaFunction else null; return NIL }
        })
        rf.set("on_packet", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                packetCb = if (a.isfunction()) a as LuaFunction else null; return NIL }
        })
        rf.set("noise_floor", object : ZeroArgFunction() {
            override fun call(): LuaValue =
                ExpansionFeed.noiseFloor?.let { LuaValue.valueOf(it) } ?: NIL
        })
        rf.set("stats", object : ZeroArgFunction() {
            override fun call(): LuaValue {
                val t = LuaTable()
                t.set("rx_packets", LuaValue.valueOf(ExpansionFeed.rxPackets))
                // TX comes from the RadioLink builders' counters via the
                // feed's airtime window companions — MainActivity mirrors
                // its link counters here.
                t.set("tx_packets", LuaValue.valueOf(txPacketsMirror))
                t.set("tx_airtime_ms", LuaValue.valueOf(txAirtimeMsMirror.toDouble()))
                t.set("chan_util_pct", LuaValue.valueOf(ExpansionFeed.chanUtilPct()))
                t.set("duty_limit_pct", LuaValue.valueOf(100))
                return t
            }
        })
        g.set("rf", rf)

        // ---------- pos ----------
        val pos = LuaTable()
        pos.set("get", object : ZeroArgFunction() {
            override fun call(): LuaValue = posTable() ?: NIL
        })
        pos.set("on_update", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                posCb = if (a.isfunction()) a as LuaFunction else null; return NIL }
        })
        // Pure helpers from the current fix (0.9.61; documented in
        // APPS.md since the spec, registered only now). No fix, or a
        // non-numeric target, reads as nil rather than a fake 0.
        pos.set("bearing_to", object : TwoArgFunction() {
            override fun call(a1: LuaValue, a2: LuaValue): LuaValue {
                if (!a1.isnumber() || !a2.isnumber()) return NIL
                val p = host.expPos() ?: return NIL
                return LuaValue.valueOf(initialBearingDeg(
                    p.lat, p.lon, a1.todouble(), a2.todouble()))
            }
        })
        pos.set("distance_m", object : TwoArgFunction() {
            override fun call(a1: LuaValue, a2: LuaValue): LuaValue {
                if (!a1.isnumber() || !a2.isnumber()) return NIL
                val p = host.expPos() ?: return NIL
                return LuaValue.valueOf(haversineM(
                    p.lat, p.lon, a1.todouble(), a2.todouble()))
            }
        })
        g.set("pos", pos)

        // ---------- node ----------
        val node = LuaTable()
        node.set("list", object : ZeroArgFunction() {
            override fun call(): LuaValue {
                val t = LuaTable()
                var i = 1
                for (n in host.expNodes().take(48)) t.set(i++, nodeTable(n))
                return t
            }
        })
        node.set("get", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                if (!a.isnumber()) return NIL
                val n = host.expNode(a.tolong()) ?: return NIL
                return nodeTable(n)
            }
        })
        g.set("node", node)

        // ---------- store ----------
        val store = LuaTable()
        store.set("get", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                val k = a.tojstring()
                return if (storeData.has(k)) jsonToLua(storeData.get(k)) else NIL
            }
        })
        store.set("set", object : TwoArgFunction() {
            override fun call(a1: LuaValue, a2: LuaValue): LuaValue {
                val k = a1.tojstring().take(64)
                if (a2.isnil()) storeData.remove(k) else storeData.put(k, luaToJson(a2))
                if (storeData.toString().toByteArray(Charsets.UTF_8).size > 262144)
                    throw LuaError("store full (256 KB per app)")
                persistStore()
                return NIL
            }
        })
        store.set("del", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                storeData.remove(a.tojstring()); persistStore(); return NIL
            }
        })
        // store.keys() (0.9.61): documented since the spec, missing
        // until now. Sorted so the array order is stable.
        store.set("keys", object : ZeroArgFunction() {
            override fun call(): LuaValue {
                val ks = mutableListOf<String>()
                val it = storeData.keys()
                while (it.hasNext()) ks.add(it.next())
                ks.sort()
                val t = LuaTable()
                for ((i, k) in ks.withIndex()) t.set(i + 1, LuaValue.valueOf(k))
                return t
            }
        })
        g.set("store", store)

        // ---------- time ----------
        val time = LuaTable()
        time.set("now", object : ZeroArgFunction() {
            override fun call(): LuaValue =
                LuaValue.valueOf(System.currentTimeMillis() / 1000.0)
        })
        time.set("every", object : TwoArgFunction() {
            override fun call(a1: LuaValue, a2: LuaValue): LuaValue {
                val ms = if (a1.isnumber()) a1.tolong().coerceIn(20, 3_600_000) else 1000
                val fn = if (a2.isfunction()) a2 as LuaFunction else return NIL
                val sc = sched ?: return NIL
                val id = timerSeq.incrementAndGet()
                timerFutures[id] = sc.scheduleAtFixedRate({
                    sliceGuarded { fn.call() }
                }, ms, ms, TimeUnit.MILLISECONDS)
                return LuaValue.valueOf(id)
            }
        })
        val onceFn = object : TwoArgFunction() {
            override fun call(a1: LuaValue, a2: LuaValue): LuaValue {
                val ms = if (a1.isnumber()) a1.tolong().coerceIn(0, 3_600_000) else 1000
                val fn = if (a2.isfunction()) a2 as LuaFunction else return NIL
                val sc = sched ?: return NIL
                val id = timerSeq.incrementAndGet()
                timerFutures[id] = sc.schedule({
                    timerFutures.remove(id)
                    sliceGuarded { fn.call() }
                }, ms, TimeUnit.MILLISECONDS)
                return LuaValue.valueOf(id)
            }
        }
        time.set("once", onceFn)
        // APPS.md documents the one-shot as time.after; time.once is
        // the long-registered name. Both point at the same function.
        time.set("after", onceFn)
        time.set("cancel", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                if (a.isnumber())
                    timerFutures.remove(a.toint())?.cancel(false)
                return NIL
            }
        })
        // Sky (0.9.61): the native Almanac's math, exposed as
        // documented. Epochs are seconds, like time.now(). Sun
        // events can be absent (polar day/night) — the keys are
        // simply left out, and solar_noon (the rise/set midpoint)
        // only exists when both do. Moon phase/illumination are
        // position-independent in Almanac's math, so the epoch
        // alone drives time.moon.
        time.set("sun", object : VarArgFunction() {
            override fun invoke(args: Varargs): Varargs {
                var lat: Double? = null; var lon: Double? = null
                if (args.narg() >= 1 && args.arg(1).isnumber()) lat = args.arg(1).todouble()
                if (args.narg() >= 2 && args.arg(2).isnumber()) lon = args.arg(2).todouble()
                if (lat == null || lon == null) {
                    val p = host.expPos() ?: return NONE
                    lat = p.lat; lon = p.lon
                }
                val ms = if (args.narg() >= 3 && args.arg(3).isnumber())
                    (args.arg(3).todouble() * 1000).toLong()
                    else System.currentTimeMillis()
                val day = Almanac.compute(lat, lon, ms)
                val t = LuaTable()
                day.sunrise?.let { t.set("rise", LuaValue.valueOf(it / 1000.0)) }
                day.sunset?.let { t.set("set", LuaValue.valueOf(it / 1000.0)) }
                if (day.sunrise != null && day.sunset != null)
                    t.set("solar_noon", LuaValue.valueOf(
                        (day.sunrise + day.sunset) / 2000.0))
                return t
            }
        })
        time.set("moon", object : OneArgFunction() {
            override fun call(a: LuaValue): LuaValue {
                val ms = if (a.isnumber()) (a.todouble() * 1000).toLong()
                    else System.currentTimeMillis()
                val day = Almanac.compute(0.0, 0.0, ms)
                val t = LuaTable()
                t.set("phase", LuaValue.valueOf(day.moonPhase))
                t.set("illum", LuaValue.valueOf(day.moonIllum))
                return t
            }
        })
        time.set("local", object : ZeroArgFunction() {
            override fun call(): LuaValue {
                val c = Calendar.getInstance()
                val t = LuaTable()
                t.set("y", LuaValue.valueOf(c.get(Calendar.YEAR)))
                t.set("mo", LuaValue.valueOf(c.get(Calendar.MONTH) + 1))
                t.set("d", LuaValue.valueOf(c.get(Calendar.DAY_OF_MONTH)))
                t.set("h", LuaValue.valueOf(c.get(Calendar.HOUR_OF_DAY)))
                t.set("m", LuaValue.valueOf(c.get(Calendar.MINUTE)))
                t.set("s", LuaValue.valueOf(c.get(Calendar.SECOND)))
                return t
            }
        })
        g.set("time", time)

        // ---------- sensors ----------
        val sensors = LuaTable()
        sensors.set("battery", object : ZeroArgFunction() {
            override fun call(): LuaValue {
                val b = host.expBattery() ?: return NIL
                val t = LuaTable()
                if (b.first != null) t.set("pct", LuaValue.valueOf(b.first!!))
                // volts (0.9.61) is the documented name; voltage is
                // the original field and stays as its alias.
                if (b.second != null) {
                    t.set("volts", LuaValue.valueOf(b.second!!))
                    t.set("voltage", LuaValue.valueOf(b.second!!))
                }
                return t
            }
        })
        sensors.set("env", object : ZeroArgFunction() {
            override fun call(): LuaValue {
                val e = host.expEnv() ?: return NIL
                if (e.first == null && e.second == null) return NIL
                val t = LuaTable()
                if (e.first != null) t.set("temp_c", LuaValue.valueOf(e.first!!))
                // hum (0.9.61) is the documented name; humidity is
                // the original field and stays as its alias.
                if (e.second != null) {
                    t.set("hum", LuaValue.valueOf(e.second!!))
                    t.set("humidity", LuaValue.valueOf(e.second!!))
                }
                return t
            }
        })
        g.set("sensors", sensors)

        // ---------- log ----------
        val log = LuaTable()
        for ((name, tag) in listOf("i" to "I", "w" to "W", "e" to "E")) {
            log.set(name, object : OneArgFunction() {
                override fun call(a: LuaValue): LuaValue {
                    host.expLog(app.id, "$tag: ${a.tojstring()}"); return NIL }
            })
        }
        g.set("log", log)

        // ---------- map (API 2, ALPR spec §4.2) ----------
        // Gated by the `map-layer` capability (§4.3): an app that
        // does not declare it does not get the namespace at all —
        // the capability list is the boundary, as with every
        // namespace the validator polices statically.
        if ("map-layer" in app.caps) {
            val map = LuaTable()
            map.set("layers", object : ZeroArgFunction() {
                override fun call(): LuaValue {
                    val t = LuaTable()
                    var i = 1
                    for (def in host.expMapLayers(app.id)) {
                        val r = LuaTable()
                        r.set("id", LuaValue.valueOf(def.layerId))
                        r.set("title", LuaValue.valueOf(def.title))
                        r.set("visible", LuaValue.valueOf(
                            MapLayers.isVisible(def.appId, def.layerId)))
                        MapLayers.pointCount(def.appId, def.layerId)?.let {
                            r.set("points", LuaValue.valueOf(it)) }
                        t.set(i++, r)
                    }
                    return t
                }
            })
            map.set("set_visible", object : TwoArgFunction() {
                override fun call(a1: LuaValue, a2: LuaValue): LuaValue =
                    LuaValue.valueOf(host.expMapSetVisible(
                        app.id, a1.tojstring(), a2.toboolean()))
            })
            map.set("set_points", object : VarArgFunction() {
                override fun invoke(args: Varargs): Varargs {
                    val a1 = args.arg(1); val a2 = args.arg(2)
                    if (!a2.istable())
                        return LuaValue.varargsOf(arrayOf(LuaValue.NIL,
                            LuaValue.valueOf("points")))
                    val lt = a2.checktable()
                    // The cap is checked on the raw table first, so
                    // an over-cap call costs no list build (§4.2).
                    if (lt.length() > MapLayers.INLINE_CAP)
                        return LuaValue.varargsOf(arrayOf(LuaValue.NIL,
                            LuaValue.valueOf("cap")))
                    val pts = ArrayList<MapLayers.PackPoint>(lt.length())
                    for (i in 1..lt.length()) {
                        val p = lt.get(i)
                        if (!p.istable()) continue
                        pts.add(MapLayers.PackPoint(
                            p.get("id").tojstring(),
                            num(p.get("lat")), num(p.get("lon")),
                            p.get("kind").let {
                                if (it.isstring()) it.tojstring() else "" },
                            p.get("source").let {
                                if (it.isstring()) it.tojstring() else "" },
                            p.get("date").let {
                                if (it.isstring()) it.tojstring() else "" }))
                    }
                    val err = host.expMapSetPoints(app.id, a1.tojstring(), pts)
                    return if (err == null) LuaValue.TRUE
                        else LuaValue.varargsOf(arrayOf(LuaValue.NIL,
                            LuaValue.valueOf(err)))
                }
            })
            map.set("on_callout", object : TwoArgFunction() {
                override fun call(a1: LuaValue, a2: LuaValue): LuaValue {
                    synchronized(calloutCbs) {
                        if (a2.isfunction())
                            calloutCbs[a1.tojstring()] = a2 as LuaFunction
                        else calloutCbs.remove(a1.tojstring())
                    }
                    return NIL
                }
            })
            map.set("on_packs_changed", object : OneArgFunction() {
                override fun call(a: LuaValue): LuaValue {
                    packsChangedCb =
                        if (a.isfunction()) a as LuaFunction else null
                    return NIL
                }
            })
            map.set("focus", object : VarArgFunction() {
                override fun invoke(args: Varargs): Varargs {
                    val la = if (args.narg() >= 1 && args.arg(1).isnumber())
                        args.arg(1).todouble() else null
                    val lo = if (args.narg() >= 2 && args.arg(2).isnumber())
                        args.arg(2).todouble() else null
                    host.expMapFocus(la, lo)
                    return NONE
                }
            })
            // -- host datapack channel (§3.3): the app asks, the
            // host's store machinery downloads. The app itself has
            // no network (APPS.md N5) — this rides the host, like
            // the catalog fetch.
            map.set("datapacks", object : OneArgFunction() {
                override fun call(a: LuaValue): LuaValue {
                    val t = LuaTable()
                    var i = 1
                    for (ps in host.expMapDatapacks(app.id, a.tojstring())) {
                        val r = LuaTable()
                        r.set("id", LuaValue.valueOf(ps.id))
                        r.set("name", LuaValue.valueOf(ps.name))
                        r.set("version", LuaValue.valueOf(ps.version))
                        r.set("state", LuaValue.valueOf(when {
                            ps.installed == null -> "none"
                            ps.update -> "update"
                            else -> "downloaded" }))
                        r.set("cameras", LuaValue.valueOf(
                            ps.installed?.cameras ?: ps.entry?.cameras ?: 0))
                        if (ps.installed != null) r.set("date",
                            LuaValue.valueOf(ps.installed.downloadedAt / 1000.0))
                        r.set("update", LuaValue.valueOf(ps.update))
                        t.set(i++, r)
                    }
                    return t
                }
            })
            map.set("download_pack", object : TwoArgFunction() {
                override fun call(a1: LuaValue, a2: LuaValue): LuaValue {
                    val fn = if (a2.isfunction()) a2 as LuaFunction else null
                    host.expMapDownloadPack(app.id, a1.tojstring()) { ok, err ->
                        if (fn != null) sliceGuarded {
                            fn.call(LuaValue.valueOf(ok),
                                if (err != null) LuaValue.valueOf(err)
                                else LuaValue.NIL)
                        }
                    }
                    return NIL
                }
            })
            map.set("open_packs", object : OneArgFunction() {
                override fun call(a: LuaValue): LuaValue {
                    host.expMapOpenPacks(app.id, a.tojstring()); return NIL }
            })
            // The host's own fix, for "Mark a Camera Here" (§13.3):
            // flockoff declares no `position` capability (§2.3), so
            // the fix it files marks against comes through here.
            map.set("my_fix", object : ZeroArgFunction() {
                override fun call(): LuaValue = posTable() ?: NIL
            })
            // -- mute / mark stores (§5.4 / §13.3): host-owned, the
            // app reads and requests; the host persists.
            map.set("mutes", object : OneArgFunction() {
                override fun call(a: LuaValue): LuaValue {
                    val t = LuaTable()
                    var i = 1
                    for (id in host.expMapMutes(app.id, a.tojstring()))
                        t.set(i++, LuaValue.valueOf(id))
                    return t
                }
            })
            map.set("set_muted", object : VarArgFunction() {
                override fun invoke(args: Varargs): Varargs {
                    host.expMapSetMuted(app.id, args.arg(1).tojstring(),
                        args.arg(2).tojstring(),
                        args.narg() >= 3 && args.arg(3).toboolean())
                    return NONE
                }
            })
            map.set("marks", object : OneArgFunction() {
                override fun call(a: LuaValue): LuaValue {
                    val t = LuaTable()
                    var i = 1
                    for (mk in host.expMapMarks(app.id, a.tojstring())) {
                        val r = LuaTable()
                        r.set("id", LuaValue.valueOf(mk.id))
                        r.set("point_id", LuaValue.valueOf(mk.pointId))
                        r.set("lat", LuaValue.valueOf(mk.lat))
                        r.set("lon", LuaValue.valueOf(mk.lon))
                        r.set("note", LuaValue.valueOf(mk.note))
                        r.set("created", LuaValue.valueOf(mk.createdAt / 1000.0))
                        t.set(i++, r)
                    }
                    return t
                }
            })
            map.set("add_mark", object : VarArgFunction() {
                override fun invoke(args: Varargs): Varargs {
                    val note = if (args.narg() >= 4) args.arg(4).tojstring() else ""
                    val (id, err) = host.expMapAddMark(app.id,
                        args.arg(1).tojstring(), num(args.arg(2)),
                        num(args.arg(3)), note)
                    return if (id != null) LuaValue.valueOf(id)
                        else LuaValue.varargsOf(arrayOf(LuaValue.NIL,
                            LuaValue.valueOf(err ?: "far")))
                }
            })
            map.set("del_mark", object : TwoArgFunction() {
                override fun call(a1: LuaValue, a2: LuaValue): LuaValue =
                    LuaValue.valueOf(host.expMapDelMark(
                        app.id, a1.tojstring(), a2.tojstring()))
            })
            map.set("share_text", object : TwoArgFunction() {
                override fun call(a1: LuaValue, a2: LuaValue): LuaValue {
                    host.expMapShare(a1.tojstring(), a2.tojstring()); return NIL }
            })
            map.set("log", object : ZeroArgFunction() {
                override fun call(): LuaValue {
                    val t = LuaTable()
                    var i = 1
                    for (ln in host.expMapLog(app.id)) {
                        val r = LuaTable()
                        r.set("t", LuaValue.valueOf(ln.t / 1000.0))
                        r.set("text", LuaValue.valueOf(ln.text))
                        t.set(i++, r)
                    }
                    return t
                }
            })
            g.set("map", map)
        }

        // ---------- alert (API 2, ALPR spec §6.3) ----------
        // Gated by the `alerts` capability, like map: an app that
        // does not declare it does not get the namespace at all.
        // Registration is pure data — the HOST evaluates natively
        // and posts the notification; no Lua runs in the
        // background (§6.1, the bounded N4 exception).
        if ("alerts" in app.caps) {
            val alert = LuaTable()
            alert.set("register", object : VarArgFunction() {
                override fun invoke(args: Varargs): Varargs {
                    val a = args.arg(1)
                    if (!a.istable())
                        return LuaValue.varargsOf(arrayOf(LuaValue.NIL,
                            LuaValue.valueOf("args")))
                    val o = a.checktable()
                    val radius = if (o.get("radius_m").isnumber())
                        o.get("radius_m").toint()
                        else AlprAlerts.DEFAULT_RADIUS_M
                    val gate = if (o.get("heading_gate").isnil()) true
                        else o.get("heading_gate").toboolean()
                    val minSpeed = if (o.get("min_speed_ms").isnumber())
                        o.get("min_speed_ms").todouble()
                        else AlprAlerts.DEFAULT_MIN_SPEED_MS
                    val cooldown = if (o.get("cooldown_s").isnumber())
                        o.get("cooldown_s").tolong()
                        else AlprAlerts.DEFAULT_COOLDOWN_S
                    val sound = if (o.get("sound").isnil()) true
                        else o.get("sound").toboolean()
                    val err = host.expAlertRegister(app.id, radius,
                        gate, minSpeed, cooldown, sound)
                    return if (err == null) LuaValue.TRUE
                        else LuaValue.varargsOf(arrayOf(LuaValue.NIL,
                            LuaValue.valueOf(err)))
                }
            })
            alert.set("unregister", object : ZeroArgFunction() {
                override fun call(): LuaValue {
                    host.expAlertUnregister(app.id); return LuaValue.TRUE }
            })
            alert.set("state", object : ZeroArgFunction() {
                override fun call(): LuaValue {
                    val s = host.expAlertState(app.id)
                    val t = LuaTable()
                    t.set("registered", LuaValue.valueOf(s.registered))
                    t.set("permission", LuaValue.valueOf(s.permission))
                    t.set("fixes", LuaValue.valueOf(s.fixes.toDouble()))
                    t.set("last_alert", LuaValue.valueOf(
                        s.lastAlertSec.toDouble()))
                    // 0.9.59: the user's Display & Units choice, so
                    // the app renders distances in the app's units.
                    t.set("units", LuaValue.valueOf(s.units))
                    return t
                }
            })
            alert.set("on_alert", object : OneArgFunction() {
                override fun call(a: LuaValue): LuaValue {
                    alertCb = if (a.isfunction()) a as LuaFunction else null
                    // §6.1: alerts that fired while no session ran
                    // are queued host-side; subscribing drains them
                    // (in order) as receipts for the log screen.
                    if (a.isfunction()) {
                        val queued = AlprAlerts.drainPending(app.id)
                        for (ev in queued) fireAlert(ev)
                    }
                    return NIL
                }
            })
            alert.set("mutes", object : ZeroArgFunction() {
                override fun call(): LuaValue {
                    val t = LuaTable()
                    var i = 1
                    for (id in host.expAlertMutes(app.id))
                        t.set(i++, LuaValue.valueOf(id))
                    return t
                }
            })
            alert.set("mute", object : OneArgFunction() {
                override fun call(a: LuaValue): LuaValue {
                    host.expAlertSetMuted(app.id, a.tojstring(), true)
                    return NIL }
            })
            alert.set("unmute", object : OneArgFunction() {
                override fun call(a: LuaValue): LuaValue {
                    host.expAlertSetMuted(app.id, a.tojstring(), false)
                    return NIL }
            })
            alert.set("open_settings", object : ZeroArgFunction() {
                override fun call(): LuaValue {
                    host.expAlertOpenSettings(app.id); return NIL }
            })
            g.set("alert", alert)
        }

        return g
    }

    /** Enqueue a callback for the current slice chain (used by the ping
     *  immediate-completion path, already on the executor thread). */
    private fun sliceLater(block: () -> Unit) {
        exec.execute {
            if (!running) return@execute
            try { runSlice(block); commitFrame() } catch (e: Throwable) { onCrash(e) }
        }
    }

    // rf.stats TX mirror — MainActivity pushes its active link's
    // counters in on every frame request (RadioLink owns the truth).
    @Volatile var txPacketsMirror: Int = 0
    @Volatile var txAirtimeMsMirror: Long = 0
}
