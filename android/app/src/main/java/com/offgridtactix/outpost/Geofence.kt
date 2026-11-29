package com.offgridtactix.outpost

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.security.SecureRandom
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt

/**
 * Geo-fencing (0.9.51, GEOFENCING-SPEC v1) — the app side, mirroring
 * the console 0.9.97 build's semantics exactly so the two clients
 * interoperate: same store shape, same evaluator, same wire format
 * (OVL1:FENCE:), same copy.
 *
 * Client-evaluated fences over the standard position traffic — no
 * firmware involvement. The store is per-phone (the uiPrefs store,
 * key "geofences") and never synced. Alerts carry the fence NAME,
 * never coordinates. PRIVATE fences are never transmitted;
 * FRIENDS/FAVORITES are display etiquette on channel 0; ROOMS ride
 * each selected room's own channel.
 *
 * The pure evaluator core ([evalCore]) has no side effects and no
 * Android dependencies; the wrapper around it owns baselines,
 * persistence, TX (the §5.2 reporter rule), and surfacing, which it
 * delegates to [host] (MainActivity). Evaluation is driven from the
 * packet path (positions as they are filed), so it works while the
 * app is backgrounded with the link up (§6.6). [init] binds the
 * store once from MainActivity.onCreate.
 */
object Geofence {
    const val STALE_MS = 30 * 60 * 1000L
    const val COOLDOWN_MS = 10 * 60 * 1000L
    const val DEDUPE_MS = 15 * 60 * 1000L
    const val TX_CAP = 3
    private const val UI_PREFS = "overland_ui"
    private const val KEY = "geofences"

    // ---------- data model (spec §2, console-identical JSON) ----------

    data class Fence(
        val id: String,
        var name: String,
        /** "point" | "waypoint" (a snapshot — the fence never follows
         *  a moved waypoint in v1). */
        var anchorType: String,
        var anchorLat: Double,
        var anchorLon: Double,
        var anchorWp: String?,
        var radiusM: Int,
        var watch: MutableList<Long>,
        /** PRIVATE | BROADCAST | FRIENDS | FAVORITES | ROOMS. */
        var route: String,
        var rooms: MutableList<Int>,
        var sound: Boolean,
        var enabled: Boolean,
        var createdAt: Long,
        var updatedAt: Long,
        /** 0.9.89 (tie model): 0 = my fence; otherwise the node
         *  number of the owner who shared it into a tied room.
         *  Only the owner edits or re-shares a fence. */
        var owner: Long = 0)

    /** Runtime state per (fence × watched node), keyed "<id>:<8hex>".
     *  [base] = the next evaluation baselines silently (§4.5);
     *  [blk] = the pair is currently FUZZ-BLOCKED (§4.3). Both ride
     *  along in the persisted store, exactly like the console's. */
    data class PairState(var s: String = "UNK", var posAt: Long = 0,
                         var lastAlert: Long = 0, var base: Boolean = true,
                         var blk: Boolean = false)

    /** Local crossing-history entry (§2.4). [dir] is "IN" / "OUT",
     *  or "" for non-crossing records (stale, fuzz, delete, skips).
     *  [dist] is the locally measured distance at the crossing fix —
     *  local surfaces only, never transmitted. */
    data class Hist(val t: Long, val fence: String, val node: Long,
                    val dir: String, val alerted: Boolean, val note: String,
                    val dist: Double? = null)

    /** A filed position: coordinates + the precision_bits its last
     *  report carried (null = not carried, assumed precise). */
    data class Pos(val lat: Double, val lon: Double, val bits: Int?)

    /** Everything the engine needs from the app around it. */
    interface Host {
        /** The node's last filed position, or null when it has none. */
        fun gfNodePos(num: Long): Pos?
        /** True when [num] is this client's own connected radio. */
        fun gfIsSelf(num: Long): Boolean
        /** This client's own connected radio's node number (0 when
         *  unknown) — the author stamp on shared definitions. */
        fun gfSelfNum(): Long
        /** Display name, falling back to short name, then !hex (§7). */
        fun gfNodeName(num: Long): String
        fun gfFriendNums(): Set<Long>
        fun gfFavNums(): Set<Long>
        /** Radio-truth rule: the room record exists AND its channel
         *  is on the connected radio under the record's name. */
        fun gfRoomOnRadio(idx: Int): Boolean
        /** True during a Remote Admin session (§8: no evaluation
         *  against the remote view, no FENCE transmissions). */
        fun gfRaActive(): Boolean
        /** Outpost Pro state (0.9.74): the evaluator keeps tracking
         *  crossings for a free client — state, history, the map —
         *  but surfacing an alert (notification, strips, the mesh
         *  announcement) is Pro. Tracking never stops, so unlocking
         *  later never produces a burst of stale alerts. */
        fun gfPro(): Boolean
        /** Hand one OVL1 payload to the radio on [channel]. */
        fun gfSend(bytes: ByteArray, channel: Int): Boolean
        /** Local log line (the app's Radio Log — local-only extras
         *  like measured distance belong here, never on the wire). */
        fun gfLogLine(text: String)
        /** A crossing THIS client detected: log + notification +
         *  system strips on each of [targets]. The engine appends
         *  the history entry itself (it owns the report note). */
        fun gfSurfaceLocal(fence: Fence, num: Long, dir: String,
                           distM: Double, targets: List<Int>, now: Long)
        /** A crossing heard from another client (already deduped and
         *  etiquette-checked by the engine). [fence] is this client's
         *  own fence of the same name, or null when it has none. */
        fun gfSurfaceReceived(fence: Fence?, num: Long, dir: String,
                              name: String, channel: Int, reporter: Long,
                              now: Long)
        /** Fences/state/history changed — refresh any live surfaces. */
        fun gfChanged()
    }

    var host: Host? = null

    /** Injectable clock (tests drive the §9 tracks with it). Wall ms:
     *  persisted receipt times are wall times, like the console's. */
    internal var nowMs: () -> Long = { System.currentTimeMillis() }
    /** Injectable watcher backoff (spec: a random 2–8 s, §5.2). */
    internal var backoffMs: () -> Long = { 2000L + (Math.random() * 6000).toLong() }

    private var appCtx: Context? = null
    private val lock = Any()
    private val fences = mutableListOf<Fence>()
    private val pairStates = mutableMapOf<String, PairState>()
    private val history = mutableListOf<Hist>()
    private var txCount = 0
    private val pending = mutableMapOf<String, ScheduledFuture<*>>()
    private val seen = LinkedHashMap<String, Long>()
    private val executor = Executors.newSingleThreadScheduledExecutor { r ->
        Thread(r, "geofence-report").apply { isDaemon = true } }

    // ---------- pure helpers ----------

    /** The POLL sanitization rule (§2.1): strip `:`, `|`, `;` and
     *  control chars, collapse whitespace, cap at 40 chars. */
    fun sanitizeName(s: String): String {
        val sb = StringBuilder()
        for (c in s) when {
            c == ':' || c == '|' || c == ';' -> sb.append(' ')
            c.code < 0x20 || c.code == 0x7F -> Unit // control chars drop
            else -> sb.append(c)
        }
        return sb.toString().replace(Regex("\\s+"), " ").trim().take(40)
    }

    fun newId(): String {
        val b = ByteArray(4); SecureRandom().nextBytes(b)
        return b.joinToString("") { "%02x".format(it.toInt() and 0xFF) }
    }

    fun hex8(num: Long): String = "%08x".format(num.toInt())

    fun pairKey(f: Fence, num: Long): String = "${f.id}:${hex8(num)}"

    /** Uncertainty U from a position's precision_bits — the product's
     *  GPS precision ladder (spec §4.2). Absent bits are precise. */
    fun uncertainty(bits: Int?): Int = when {
        bits == null -> 25
        bits >= 32 -> 25
        bits >= 15 -> 100
        bits == 14 -> 1609
        bits == 13 -> 4828
        bits == 12 -> 8047
        bits == 11 -> 16094
        else -> 32188
    }

    /** Decision band B = max(h, U), h = clamp(10% of radius, 10, 100). */
    fun band(radiusM: Int, u: Int): Double {
        val h = (0.10 * radiusM).coerceIn(10.0, 100.0)
        return maxOf(h, u.toDouble())
    }

    fun approxMi(u: Int): String {
        val mi = u / 1609.34
        return if (mi >= 0.95) "~${mi.roundToInt()} mi"
        else "~${"%.1f".format(mi)} mi"
    }

    private fun approxKm(u: Int): String {
        val km = u / 1000.0
        return if (km >= 9.95) "~${km.roundToInt()} km"
        else "~${"%.1f".format(km)} km"
    }

    /** How rough a shared position is, in the user's units
     *  (0.9.63: was miles-only, whatever the units preference). */
    fun approxDist(u: Int, metric: Boolean): String = when {
        !metric -> approxMi(u)
        u >= 1000 -> approxKm(u)
        else -> "~$u m"
    }

    /** A fence's size in the user's units (0.9.63: was raw meters
     *  whatever the units preference). */
    fun fenceSize(radiusM: Int, metric: Boolean): String = when {
        metric -> if (radiusM >= 1000) {
            val km = radiusM / 1000.0
            if (km == Math.floor(km)) "${km.toInt()} km" else "$km km"
        } else "$radiusM m"
        radiusM >= 1609 -> {
            val mi = Math.round(radiusM / 1609.34 * 10.0) / 10.0
            if (mi == Math.floor(mi)) "${mi.toInt()} mi" else "$mi mi"
        }
        else -> "${Math.round(radiusM * 3.28084 / 10.0) * 10} ft"
    }

    /** The §6.4 fuzz warning (0.9.63: rewritten in plain words —
     *  the privacy rough-area is bigger than the whole fence, so
     *  going in and coming out look the same and no alert can
     *  fire; no band math, no jargon). */
    fun fuzzText(name: String, u: Int, radiusM: Int, metric: Boolean): String =
        "⚠ $name only shares a rough position — within " +
            "${approxDist(u, metric)}. This fence " +
            "(${fenceSize(radiusM, metric)}) is smaller than that " +
            "rough area, so the app can't tell when $name goes in " +
            "or out, and it won't alert for them. Make the fence " +
            "bigger than ${approxDist(u, metric)}, or watch a node " +
            "that shares a more exact position."

    fun routeLabel(r: String): String = when (r) {
        "PRIVATE" -> "Private — only this device"
        "BROADCAST" -> "Public Mesh — broadcast"
        "FRIENDS" -> "Friends"
        "FAVORITES" -> "Favorites"
        "ROOMS" -> "Selected Rooms"
        else -> r
    }

    /** 0.9.89 (tie model, owner's decision 2026-11-28): a fence is
     *  tied to one room, several rooms, or nothing (Solo). [rooms]
     *  IS the tie set — a non-empty set means the fence is shared
     *  into those rooms; empty means Solo, never transmitted. */
    fun Fence.isShared(): Boolean = rooms.isNotEmpty()

    /** The card's tie line — names the actual rooms, never a
     *  generic label (owner complaint 2026-11-28). */
    fun tieLabel(f: Fence, roomName: (Int) -> String?): String =
        if (!f.isShared()) "Solo — only this phone"
        else "Shared with " + f.rooms.joinToString(", ") {
            roomName(it) ?: "CH $it" }

    fun routeLogWord(r: String): String = when (r) {
        "PRIVATE" -> "private"
        "BROADCAST" -> "public mesh"
        "FRIENDS" -> "friends"
        "FAVORITES" -> "favorites"
        "ROOMS" -> "selected rooms"
        else -> "private"
    }

    /** Haversine in meters (the console's distMeters). */
    fun distMeters(la1: Double, lo1: Double, la2: Double, lo2: Double): Double {
        val dLa = Math.toRadians(la2 - la1)
        val dLo = Math.toRadians(lo2 - lo1)
        val a = sin(dLa / 2) * sin(dLa / 2) +
            cos(Math.toRadians(la1)) * cos(Math.toRadians(la2)) *
            sin(dLo / 2) * sin(dLo / 2)
        return 6371000.0 * 2 * atan2(sqrt(a), sqrt(1 - a))
    }

    /** The §7 rendered alert text (name + node + direction only). */
    fun alertText(nodeName: String, dir: String, fenceName: String): String =
        "⬢ $nodeName ${if (dir == "IN") "entered" else "left"} $fenceName"

    /** Manager chip label for one watched pair (§7): IN · OUT ·
     *  — (unknown/stale) · FUZZY (blocked). */
    fun chipLabel(f: Fence, num: Long): String {
        val st = pairStates[pairKey(f, num)] ?: return "—"
        return when {
            st.blk -> "FUZZY"
            st.s == "UNK" -> "—"
            else -> st.s
        }
    }

    // ---------- the pure evaluator core (spec §4.1/§4.3/§4.4) ----------

    data class CoreState(val s: String, val lastAlert: Long)
    data class CoreResult(val s: String, val alert: String?,
                          val blocked: Boolean, val note: String?)

    /**
     * No side effects. FUZZ-BLOCKED pairs still track raw state but
     * never alert; the wrapper owns baselines, persistence, TX, and
     * surfacing. ENTER at dist ≤ R−B, LEAVE at dist ≥ R+B; transitions
     * out of UNK re-derive silently; a KNOWN→KNOWN transition inside
     * the cooldown still moves the state and reports note "cooldown".
     */
    fun evalCore(st: CoreState, radiusM: Int, distM: Double,
                 uncertM: Int, now: Long): CoreResult {
        val b = band(radiusM, uncertM)
        val blocked = b >= radiusM
        var s = st.s
        var alert: String? = null
        var note: String? = null
        if (distM <= radiusM - b) {
            if (s == "OUT") {
                s = "IN"
                if (!blocked) {
                    if (now - st.lastAlert >= COOLDOWN_MS) alert = "IN"
                    else note = "cooldown"
                }
            } else if (s == "UNK") s = "IN"
        } else if (distM >= radiusM + b) {
            if (s == "IN") {
                s = "OUT"
                if (!blocked) {
                    if (now - st.lastAlert >= COOLDOWN_MS) alert = "OUT"
                    else note = "cooldown"
                }
            } else if (s == "UNK") s = "OUT"
        }
        return CoreResult(s, alert, blocked, note)
    }

    // ---------- store (spec §2.3: uiPrefs key "geofences") ----------

    /** Test-only store override (the §9 harness runs on a bare JVM,
     *  where SharedPreferences does not exist). */
    internal class TestIo(val read: () -> String?, val write: (String) -> Unit)
    internal var testIo: TestIo? = null

    private fun readStore(): String? = testIo?.read?.invoke() ?: appCtx?.let {
        it.getSharedPreferences(UI_PREFS, Context.MODE_PRIVATE)
            .getString(KEY, null) }

    private fun writeStore(json: String) {
        val io = testIo
        if (io != null) { io.write(json); return }
        appCtx?.getSharedPreferences(UI_PREFS, Context.MODE_PRIVATE)
            ?.edit()?.putString(KEY, json)?.apply()
    }

    /** Bind the store and load it (MainActivity.onCreate). Client
     *  start re-baselines every pair (§4.5); a persisted state older
     *  than the staleness limit re-derives to UNK (§2.2). */
    fun init(ctx: Context) {
        appCtx = ctx.applicationContext ?: ctx
        synchronized(lock) { loadLocked() }
    }

    /** Test-only load through [testIo] (no Context on a bare JVM). */
    internal fun loadForTest() {
        synchronized(lock) { loadLocked() }
    }

    private fun loadLocked() {
            fences.clear(); pairStates.clear(); history.clear()
            try {
                val raw = readStore() ?: return
                val o = JSONObject(raw)
                val fa = o.optJSONArray("fences") ?: JSONArray()
                for (i in 0 until fa.length())
                    fenceFromJson(fa.getJSONObject(i))?.let { fences.add(it) }
                val so = o.optJSONObject("state") ?: JSONObject()
                val keys = so.keys()
                while (keys.hasNext()) {
                    val k = keys.next()
                    val j = so.getJSONObject(k)
                    pairStates[k] = PairState(
                        j.optString("s", "UNK"), j.optLong("posAt", 0),
                        j.optLong("lastAlert", 0),
                        j.optBoolean("base", true), j.optBoolean("blk", false))
                }
                val ha = o.optJSONArray("history") ?: JSONArray()
                for (i in 0 until ha.length()) {
                    val j = ha.getJSONObject(i)
                    history.add(Hist(j.optLong("t", 0), j.optString("fence", ""),
                        j.optLong("node", 0), j.optString("dir", ""),
                        j.optBoolean("alerted", false), j.optString("note", ""),
                        if (j.has("dist")) j.optDouble("dist", 0.0) else null))
                }
            } catch (_: Exception) {
                fences.clear(); pairStates.clear(); history.clear()
            }
            val now = nowMs()
            for (st in pairStates.values) {
                st.base = true
                if (st.posAt > 0 && now - st.posAt > STALE_MS) st.s = "UNK"
            }
    }

    private fun save() {
        try {
            val fa = JSONArray()
            fences.forEach { fa.put(fenceToJson(it)) }
            val so = JSONObject()
            for ((k, st) in pairStates) so.put(k, JSONObject()
                .put("s", st.s).put("posAt", st.posAt)
                .put("lastAlert", st.lastAlert)
                .put("base", st.base).put("blk", st.blk))
            val ha = JSONArray()
            history.take(50).forEach { h ->
                val j = JSONObject()
                    .put("t", h.t).put("fence", h.fence).put("node", h.node)
                    .put("dir", h.dir).put("alerted", h.alerted)
                    .put("note", h.note)
                h.dist?.let { j.put("dist", it) }
                ha.put(j)
            }
            val root = JSONObject().put("fences", fa).put("state", so)
                .put("history", ha)
            writeStore(root.toString())
        } catch (_: Exception) {}
    }

    private fun fenceToJson(f: Fence): JSONObject = JSONObject()
        .put("id", f.id).put("name", f.name)
        .put("anchor", JSONObject().put("type", f.anchorType)
            .put("lat", f.anchorLat).put("lon", f.anchorLon))
        .put("anchorWp", f.anchorWp ?: JSONObject.NULL)
        .put("radiusM", f.radiusM)
        .put("watch", JSONArray().apply { f.watch.forEach { put(it) } })
        .put("route", f.route)
        .put("rooms", JSONArray().apply { f.rooms.forEach { put(it) } })
        .put("sound", f.sound).put("enabled", f.enabled)
        .put("createdAt", f.createdAt).put("updatedAt", f.updatedAt)
        .put("owner", f.owner)

    private fun fenceFromJson(j: JSONObject): Fence? = try {
        val a = j.getJSONObject("anchor")
        val wa = j.optJSONArray("watch") ?: JSONArray()
        val watch = mutableListOf<Long>()
        for (i in 0 until wa.length()) watch.add(wa.getLong(i))
        val ra = j.optJSONArray("rooms") ?: JSONArray()
        val rooms = mutableListOf<Int>()
        for (i in 0 until ra.length()) rooms.add(ra.getInt(i))
        // 0.9.89 migration: the old audience routes collapse into
        // the tie — PRIVATE stays Solo, ROOMS keeps its rooms as
        // the tie, BROADCAST/FRIENDS/FAVORITES become Solo.
        val rawRoute = j.optString("route", "PRIVATE")
        val migRoute: String
        when (rawRoute) {
            "ROOMS" -> migRoute = "ROOMS"
            else -> { migRoute = "PRIVATE"; rooms.clear() }
        }
        Fence(
            j.getString("id"), j.getString("name"),
            a.optString("type", "point"),
            a.getDouble("lat"), a.getDouble("lon"),
            if (j.isNull("anchorWp")) null else j.optString("anchorWp", null),
            j.getInt("radiusM"), watch,
            migRoute, rooms,
            j.optBoolean("sound", true), j.optBoolean("enabled", true),
            j.optLong("createdAt", 0), j.optLong("updatedAt", 0),
            j.optLong("owner", 0))
    } catch (_: Exception) { null }

    fun fencesSnapshot(): List<Fence> = synchronized(lock) { fences.toList() }
    fun historySnapshot(): List<Hist> = synchronized(lock) { history.toList() }
    fun pairState(f: Fence, num: Long): PairState? =
        synchronized(lock) { pairStates[pairKey(f, num)] }

    private fun addHistory(e: Hist) {
        history.add(0, e)
        while (history.size > 50) history.removeAt(history.size - 1)
        save()
    }

    // ---------- CRUD (spec §8 semantics) ----------

    /** Create or replace a fence. Returns the refusal message on a
     *  duplicate name (compared case-insensitively), else null.
     *  Edits prune pair state for nodes removed from the watch list;
     *  creation and edits re-baseline every pair silently (§4.5). */
    fun saveFence(fence: Fence): String? {
        var oldRooms: List<Int> = emptyList()
        synchronized(lock) {
            if (fences.any { it.id != fence.id &&
                    it.name.equals(fence.name, ignoreCase = true) })
                return "You already have a fence with this name."
            val old = fences.firstOrNull { it.id == fence.id }
            if (old != null) {
                oldRooms = old.rooms.toList()
                for (num in old.watch)
                    if (num !in fence.watch)
                        pairStates.remove(pairKey(old, num))
                fences[fences.indexOf(old)] = fence
            } else fences.add(fence)
            baselineFenceLocked(fence)
            save()
        }
        host?.gfChanged()
        // 0.9.89: an owner's save re-shares the definition into the
        // tied rooms; rooms it left get the delete so member phones
        // drop (or untie) their copies.
        if (fence.owner == 0L) {
            shareDefLocked(fence)
            val h = host
            if (h != null && !h.gfRaActive())
                for (idx in oldRooms - fence.rooms.toSet())
                    h.gfSend(Overland.buildFenceDel(fence.id,
                        h.gfSelfNum()), idx)
        }
        return null
    }

    /** Broadcast this fence's definition on each tied channel the
     *  connected radio actually carries. Owner-side only. */
    private fun shareDefLocked(f: Fence) {
        val h = host ?: return
        if (f.owner != 0L || f.rooms.isEmpty() || h.gfRaActive()) return
        val wire = Overland.buildFenceDef(f.id, h.gfSelfNum(),
            f.anchorLat, f.anchorLon, f.radiusM, f.sound, f.enabled,
            f.watch, f.name)
        for (idx in f.rooms)
            if (h.gfRoomOnRadio(idx)) h.gfSend(wire, idx)
    }

    /** A definition heard on [channel]: file or update the shared
     *  fence, tied to the channel it arrived on (the local index of
     *  that room on THIS phone). My own fences are never touched. */
    fun applyRemoteDef(d: Overland.Ovl.FenceDef, channel: Int) {
        synchronized(lock) {
            val ex = fences.firstOrNull { it.id == d.id }
            if (ex != null && ex.owner == 0L) return
            if (ex != null && ex.owner != d.owner) return
            val rooms = (ex?.rooms ?: mutableListOf()).apply {
                if (channel !in this) add(channel) }
            val f = Fence(d.id, d.name, "point", d.lat, d.lon, null,
                d.radiusM, d.watch.toMutableList(), "ROOMS", rooms,
                d.sound, d.enabled,
                ex?.createdAt ?: nowMs(), nowMs(), d.owner)
            if (ex != null) fences[fences.indexOf(ex)] = f
            else fences.add(f)
            baselineFenceLocked(f)
            save()
        }
        host?.gfChanged()
    }

    /** The owner's delete heard on the wire: drop my copy. */
    fun applyRemoteDel(id: String, owner: Long) {
        synchronized(lock) {
            val f = fences.firstOrNull { it.id == id } ?: return
            if (f.owner == 0L || f.owner != owner) return
            fences.remove(f)
            pairStates.keys.filter { it.startsWith("$id:") }
                .forEach { pairStates.remove(it) }
            save()
        }
        host?.gfChanged()
    }

    fun deleteFence(id: String) {
        synchronized(lock) {
            val f = fences.firstOrNull { it.id == id } ?: return
            // 0.9.89: deleting my shared fence unshares it — member
            // phones drop their copies on the FDEL.
            if (f.owner == 0L && f.rooms.isNotEmpty()) {
                val h = host
                if (h != null && !h.gfRaActive()) {
                    val wire = Overland.buildFenceDel(f.id, h.gfSelfNum())
                    for (idx in f.rooms)
                        if (h.gfRoomOnRadio(idx)) h.gfSend(wire, idx)
                }
            }
            fences.remove(f)
            pairStates.keys.filter { it.startsWith("$id:") }
                .forEach { pairStates.remove(it) }
            addHistory(Hist(nowMs(), f.name, 0, "", false,
                "Fence \"${f.name}\" deleted."))
            save()
        }
        host?.gfChanged()
    }

    fun setEnabled(id: String, on: Boolean) {
        synchronized(lock) {
            val f = fences.firstOrNull { it.id == id } ?: return
            f.enabled = on
            f.updatedAt = nowMs()
            if (on) baselineFenceLocked(f) // re-enabling baselines (§4.5)
            save()
        }
        host?.gfChanged()
    }

    // ---------- baselines (spec §4.5) ----------

    private fun baselineFenceLocked(f: Fence) {
        for (num in f.watch) pairStates[pairKey(f, num)]?.base = true
    }

    /** A fresh config stream (connect / reconnect) re-baselines
     *  every pair; alerts resume from the next witnessed transition. */
    fun baselineAll() {
        synchronized(lock) { for (st in pairStates.values) st.base = true }
    }

    fun baselineFence(f: Fence) {
        synchronized(lock) { baselineFenceLocked(f) }
    }

    // ---------- evaluation engine ----------

    /** A position for [num] was just filed on its node record.
     *  Drives every enabled fence watching it (§3/§4). */
    fun onPosition(num: Long) {
        val h = host ?: return
        if (num == 0L || h.gfRaActive()) return // §8: no RA-session view
        val pos = h.gfNodePos(num) ?: return
        synchronized(lock) {
            if (fences.none { it.enabled && num in it.watch }) return
            txCount = 0 // the §5.2 send cap is per position update
            var changed = false
            for (f in fences) {
                if (!f.enabled || num !in f.watch) continue
                if (evalPairLocked(h, f, num, pos, nowMs())) changed = true
            }
            if (changed) { save(); h.gfChanged() }
        }
    }

    private fun evalPairLocked(h: Host, f: Fence, num: Long,
                               pos: Pos, now: Long): Boolean {
        val key = pairKey(f, num)
        val st = pairStates.getOrPut(key) { PairState() }
        val dist = distMeters(pos.lat, pos.lon, f.anchorLat, f.anchorLon)
        val u = uncertainty(pos.bits)
        val res = evalCore(CoreState(st.s, st.lastAlert), f.radiusM, dist, u, now)
        val wasBlk = st.blk
        // Unblocking re-baselines silently (§4.5), like a fresh start.
        val baseline = st.base || (wasBlk && !res.blocked)
        st.base = false
        st.posAt = now
        val changed = res.s != st.s || res.blocked != wasBlk
        st.s = res.s
        st.blk = res.blocked
        if (res.blocked && !wasBlk) {
            addHistory(Hist(now, f.name, num, "", false,
                "position too fuzzy — not alerted"))
            h.gfLogLine("Geo-fence: ${h.gfNodeName(num)}'s shared position " +
                "is too fuzzy to judge ${f.name} crossings.")
        }
        if (res.alert != null) {
            if (!baseline) {
                st.lastAlert = now
                surfaceLocalLocked(h, f, num, res.alert, dist, now)
            }
        } else if (res.note == "cooldown" && !baseline) {
            addHistory(Hist(now, f.name, num, res.s, false,
                "cooldown — not alerted", dist))
        }
        return changed || res.alert != null
    }

    /** 60 s staleness sweep (§4.5): a pair whose last position is
     *  older than 30 min re-derives to UNK, silently; the sweep also
     *  re-checks fuzz-block status against each node's latest bits. */
    fun sweep() {
        val h = host ?: return
        synchronized(lock) {
            val now = nowMs()
            var changed = false
            for (f in fences) {
                if (!f.enabled) continue
                for (num in f.watch) {
                    val st = pairStates[pairKey(f, num)] ?: continue
                    if (st.s != "UNK" && st.posAt > 0 &&
                        now - st.posAt > STALE_MS) {
                        st.s = "UNK"; changed = true
                        addHistory(Hist(now, f.name, num, "", false,
                            "re-derived (stale) — not alerted"))
                        h.gfLogLine("Geo-fence: ${h.gfNodeName(num)}'s " +
                            "position for ${f.name} is stale — state " +
                            "cleared (no alert).")
                    }
                    val pos = h.gfNodePos(num)
                    if (pos != null) {
                        val blk = band(f.radiusM, uncertainty(pos.bits)) >= f.radiusM
                        if (blk != st.blk) {
                            st.blk = blk; changed = true
                            if (blk) {
                                addHistory(Hist(now, f.name, num, "",
                                    false, "position too fuzzy — not alerted"))
                                h.gfLogLine("Geo-fence: ${h.gfNodeName(num)}'s " +
                                    "shared position is too fuzzy to judge " +
                                    "${f.name} crossings.")
                            }
                        }
                    }
                }
            }
            if (changed) { save(); h.gfChanged() }
        }
    }

    // ---------- reporting (spec §5.2/§5.3) ----------

    private fun surfaceLocalLocked(h: Host, f: Fence, num: Long,
                                   dir: String, dist: Double, now: Long) {
        // 0.9.74 (Pro): a free client tracks the crossing (the pair
        // state already advanced in the caller) but does not alert —
        // no notification, no strips, no announcement on the mesh.
        if (!h.gfPro()) {
            addHistory(Hist(now, f.name, num, dir, false,
                "Outpost Pro required — tracked, not alerted", dist))
            return
        }
        // 0.9.89 (tie model): crossings post into the tied rooms
        // and nowhere else; a Solo fence alerts only on this phone.
        val targets = mutableListOf<Int>()
        if (f.isShared()) {
            for (idx in f.rooms) {
                if (h.gfRoomOnRadio(idx)) targets.add(idx)
                else addHistory(Hist(now, f.name, 0, "", false,
                    "room not on this radio — skipped"))
            }
        }
        h.gfSurfaceLocal(f, num, dir, dist, targets, now)
        var note = ""
        if (f.isShared() && targets.isNotEmpty())
            note = reportLocked(h, f, num, dir, targets)
        addHistory(Hist(now, f.name, num, dir, true, note, dist))
    }

    /** The reporter rule (§5.2): the watched node's own client sends
     *  at once; a watcher waits a random 2–8 s and yields to an
     *  identical alert heard in the window ([onFenceReceived] cancels
     *  the timer). At most [TX_CAP] routed alerts per position
     *  update. Returns the history note. */
    private fun reportLocked(h: Host, f: Fence, num: Long, dir: String,
                             targets: List<Int>): String {
        if (h.gfRaActive()) return "" // §8: no TX during a RA session
        if (txCount >= TX_CAP) return "send cap — local only"
        val wireDir = if (dir == "IN") "E" else "L"
        val key = "${hex8(num)}:$wireDir:${f.name}"
        if (!h.gfIsSelf(num) && pending.containsKey(key))
            return "watcher-report"
        txCount++
        val wire = Overland.buildFence(hex8(num), wireDir, f.name)
        if (h.gfIsSelf(num)) {
            for (ch in targets) h.gfSend(wire, ch)
            return "self-report"
        }
        val fut = executor.schedule({
            synchronized(lock) { pending.remove(key) }
            if (!h.gfRaActive()) for (ch in targets) h.gfSend(wire, ch)
        }, backoffMs(), TimeUnit.MILLISECONDS)
        pending[key] = fut
        return "watcher-report"
    }

    /** A received FENCE alert (§5.1–§5.3): identical crossings dedupe
     *  for 15 min; a pending watcher send for the same crossing is
     *  cancelled (we heard it reported); the receiver surfaces per
     *  its own fence of the same name; an alert about our own radio
     *  marks the pair silently (§5.2 rule 4). */
    fun onFenceReceived(from: Long, channel: Int,
                        node: Long, wireDir: String, name: String) {
        val h = host ?: return
        if (h.gfIsSelf(from)) return // our own report coming back
        synchronized(lock) {
            val now = nowMs()
            val dir = if (wireDir == "E") "IN" else "OUT"
            val dkey = "$node:$wireDir:$name"
            val pkey = "${hex8(node)}:$wireDir:$name"
            pending.remove(pkey)?.let { fut ->
                fut.cancel(false)
                addHistory(Hist(now, name, node, dir, false,
                    "heard from !${hex8(from)}"))
            }
            val seenAt = seen[dkey]
            if (seenAt != null && now - seenAt < DEDUPE_MS) return
            seen[dkey] = now
            if (seen.size > 200) seen.remove(seen.keys.first())
            if (h.gfIsSelf(node)) {
                // Authoritative for our own pair state (§5.2 rule 4).
                for (f in fences) {
                    if (f.name.equals(name, ignoreCase = true) &&
                        node in f.watch)
                        pairStates[pairKey(f, node)]?.s = dir
                }
                save(); h.gfChanged()
            }
            val lf = fences.firstOrNull {
                it.name.equals(name, ignoreCase = true) }
            // 0.9.89 (tie model): a heard crossing surfaces only
            // against a fence I share (or don't hold at all); a
            // Solo fence of the same name is a different fence.
            var surface = true
            if (lf != null && !lf.isShared()) surface = false
            if (!surface) return
            h.gfSurfaceReceived(lf, node, dir, name, channel, from, now)
            addHistory(Hist(now, name, node, dir, true,
                "heard from !${hex8(from)}"))
            save()
        }
    }

    /** Test-only reset (the §9 harness): clears all in-memory state. */
    internal fun resetForTest() {
        synchronized(lock) {
            fences.clear(); pairStates.clear(); history.clear()
            seen.clear(); txCount = 0
            pending.values.forEach { it.cancel(false) }
            pending.clear()
        }
    }

    /** Test-only fence install without persistence or UI callbacks. */
    internal fun installForTest(f: Fence) {
        synchronized(lock) { fences.add(f) }
    }
}
