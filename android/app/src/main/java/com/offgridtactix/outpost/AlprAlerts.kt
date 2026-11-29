package com.offgridtactix.outpost

import android.Manifest
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.media.AudioAttributes
import android.media.RingtoneManager
import android.os.Build
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import kotlin.math.abs

/**
 * Host proximity-alert service for expansion apps (0.9.58,
 * ALPR-ALERTS-SPEC §6/§7 — Flock Off v1b).
 *
 * The one bounded exception to the sandbox's no-background rule
 * (APPS.md N4): a Lua app hands the host a pure-data REGISTRATION
 * (which datapack family to watch, radius, gates, cooldown, sound);
 * the host evaluates it natively against the phone's own fixes and
 * posts the notification itself. No Lua runs in the background,
 * ever. Lua callbacks ([bindSession] sinks) are delivery receipts
 * for the app's log screen, not the alert path (§6.1).
 *
 * The evaluator mirrors the geo-fence core's discipline (§7.2):
 * a pure per-pair core ([evalPair]) with hysteresis band
 * B = max(h, U) — h = clamp(10% of radius, 10, 50) m here, U = the
 * fix's own accuracy radius — baseline-on-arm, per-camera cooldown,
 * re-arm only outside R+B with the cooldown expired. Candidates
 * come from the same pack tiles the map renders (§5.3), via
 * [MapLayers]; mutes are the host mute store (§7.5), so a muted
 * camera is silent here exactly as it is dimmed there. Marks
 * evaluate like dataset cameras (§10).
 *
 * Privacy (§12): the dataset is fully offline, evaluation is
 * on-device, and nothing about location or alert history ever
 * leaves the phone — no mesh traffic carries ALPR data. The store
 * is one JSON file in the app's private files; removing the app
 * removes its registrations with its data ([forgetApp]).
 */
object AlprAlerts {
    const val DEFAULT_RADIUS_M = 300
    const val DEFAULT_MIN_SPEED_MS = 3.0
    const val DEFAULT_COOLDOWN_S = 12L * 3600L
    const val CLUSTER_M = 50.0
    const val STALE_FIX_MS = 30_000L
    private const val STORE_FILE = "alpr-alerts.json"
    private const val PENDING_CAP = 100

    // ---------- data model ----------

    /** One app's watch registration — pure data (§6.3). [family] /
     *  [layerId] / [copy] come from the app's manifest `alerts`
     *  declaration, resolved by the host bridge; the policy numbers
     *  come from the app's alert.register() call. */
    data class Registration(
        val appId: String, val family: String, val layerId: String,
        val copy: String, var radiusM: Int, var headingGate: Boolean,
        var minSpeedMs: Double, var cooldownS: Long, var sound: Boolean,
        var registeredAt: Long)

    /** A fired alert, delivered to a running session or queued for
     *  its next run (§6.1). [t] is epoch ms. */
    data class AlertEvent(val pointId: String, val distM: Double,
                          val t: Long, val count: Int)

    /** Per (app × camera) runtime state. [s] is "ARMED" or
     *  "ALERTED"; [lastDist] feeds the closing test (§7.3). */
    data class PairState(var s: String = "ARMED", var lastAlert: Long = 0,
                         var lastDist: Double? = null)

    /** One phone fix, adapter-shaped (§7.1). Null speed/course/
     *  accuracy mean the provider did not report them. */
    data class Fix(val lat: Double, val lon: Double, val accM: Double?,
                   val speedMs: Double?, val courseDeg: Double?,
                   val timeMs: Long)

    /** What alert.state() hands the app (§6.3). [units] is the
     *  user's Display & Units choice ("metric" / "imperial",
     *  0.9.59) so the app renders distances in the same units as
     *  the rest of the app. */
    data class StateView(val registered: Boolean, val permission: String,
                         val fixes: Long, val lastAlertSec: Long,
                         val units: String = "metric")

    /** A notification ready to post — the harness seam. */
    data class AlertPost(val appId: String, val title: String,
                         val body: String, val sound: Boolean,
                         val lat: Double, val lon: Double,
                         val layerId: String, val count: Int,
                         val distM: Double)

    // ---------- seams (tests drive the bare JVM through these) ----------

    /** Injectable clock (wall ms), like Geofence.nowMs. */
    internal var nowMs: () -> Long = { System.currentTimeMillis() }
    /** Notification sink; init() binds the real poster, the harness
     *  binds a capture list. */
    internal var postFn: (AlertPost) -> Unit = {}
    /** The user's units choice: the shared "overland_ui" prefs,
     *  key "units", default imperial — the same pref (and the
     *  same default) MainActivity.unitsMetric() reads, so alert
     *  distances follow Setup → Display & Units like every other
     *  surface (0.9.59). Injectable for the harness: with no
     *  Context (bare JVM) it reports metric, the behaviour the
     *  original checks were written against; on device appCtx is
     *  bound by init() before anything evaluates. */
    internal var unitsMetricFn: () -> Boolean = {
        val ctx = appCtx
        if (ctx == null) true
        else ctx.getSharedPreferences("overland_ui",
            Context.MODE_PRIVATE)
            .getString("units", "imperial") == "metric"
    }

    /** True when the user runs metric (Display & Units). */
    fun unitsMetric(): Boolean = unitsMetricFn()
    /** Test-only store override (no Context on a bare JVM). */
    internal class TestIo(val read: () -> String?, val write: (String) -> Unit)
    internal var testIo: TestIo? = null

    private var appCtx: Context? = null
    private val lock = Any()
    private val regs = mutableMapOf<String, Registration>()
    private val pairs = mutableMapOf<String, PairState>()
    private val pending = mutableMapOf<String, ArrayDeque<AlertEvent>>()
    private val fixesCount = mutableMapOf<String, Long>()
    private val lastAlertAt = mutableMapOf<String, Long>()
    /** Apps whose next fix baselines silently (§7.2): set on
     *  registration, settings change, pack update, service start. */
    private val baselinePending = mutableSetOf<String>()
    private val sinks = mutableMapOf<String, (AlertEvent) -> Unit>()
    @Volatile private var notifSeq = 0
    /** Nearest candidate distance from the most recent evaluation
     *  (the alert service's intake-tier input, §6.4). */
    @Volatile var lastNearestM: Double? = null
        private set

    // ---------- pure evaluator core (§7.2) ----------

    /** Decision band B = max(h, U); h = clamp(10% of radius, 10, 50). */
    fun band(radiusM: Int, uncertM: Double): Double {
        val h = (0.10 * radiusM).coerceIn(10.0, 50.0)
        return maxOf(h, uncertM)
    }

    data class CoreResult(val s: String, val alert: Boolean,
                          val blocked: Boolean)

    /**
     * No side effects. ENTER (ARMED → ALERTED + alert) at
     * dist ≤ R−B with [approachOk] (speed + heading gates, §7.3);
     * re-arm (ALERTED → ARMED) at dist ≥ R+B once the cooldown has
     * expired. When B ≥ R the fix cannot prove an approach: no
     * alert, no transition (the pair's distance still tracks in the
     * wrapper). There is no LEAVE alert — a camera alert is an
     * approach warning, not a crossing report.
     */
    fun evalPair(state: String, radiusM: Int, distM: Double,
                 uncertM: Double, approachOk: Boolean,
                 cooldownMs: Long, lastAlert: Long, now: Long): CoreResult {
        val b = band(radiusM, uncertM)
        if (b >= radiusM) return CoreResult(state, false, true)
        var s = state
        var alert = false
        if (s == "ARMED" && distM <= radiusM - b && approachOk) {
            s = "ALERTED"; alert = true
        } else if (s == "ALERTED" && distM >= radiusM + b &&
            now - lastAlert >= cooldownMs) {
            s = "ARMED"
        }
        return CoreResult(s, alert, false)
    }

    /** Smallest angular distance between two headings, degrees. */
    fun angleDiff(a: Double, b: Double): Double {
        val d = abs(a - b) % 360.0
        return if (d > 180.0) 360.0 - d else d
    }

    /** Distance at alert, rounded to 2 significant figures (§11),
     *  rendered in the user's units (0.9.59): metric exactly as
     *  before; imperial in feet under a mile and miles at/above
     *  it — the same unit split the app's own distance formatters
     *  use, carried at this formatter's 2-significant-figure
     *  rounding instead of their one-decimal form. */
    fun fmtDist(distM: Double): String {
        if (unitsMetric()) {
            if (distM >= 1000.0) {
                val km = Math.round(distM / 100.0) / 10.0
                return if (km == Math.floor(km)) "${km.toInt()} km"
                else "$km km"
            }
            val r = when {
                distM >= 100.0 -> Math.round(distM / 10.0) * 10
                distM >= 10.0 -> Math.round(distM).toInt()
                else -> Math.round(distM).toInt()
            }
            return "$r m"
        }
        val ft = distM * 3.28084
        if (ft < 5280.0) {
            val r = when {
                ft >= 100.0 -> Math.round(ft / 10.0) * 10
                else -> Math.round(ft)
            }
            return "${grouped(r)} ft"
        }
        val mi = Math.round(distM / 1609.34 * 10.0) / 10.0
        return if (mi == Math.floor(mi)) "${mi.toInt()} mi"
        else "$mi mi"
    }

    /** Thousands-grouped integer ("1,000"), locale-free so the
     *  string is identical on device and in the harness. */
    private fun grouped(n: Long): String {
        val s = n.toString()
        val sb = StringBuilder()
        for (i in s.indices) {
            if (i > 0 && (s.length - i) % 3 == 0) sb.append(',')
            sb.append(s[i])
        }
        return sb.toString()
    }

    // ---------- lifecycle / store ----------

    /** 0.9.74: the sounding Flock Alert channel is owned by the
     *  app's SoundSys (the category's current sound choice), set by
     *  MainActivity at startup. Null (tests) falls back to the
     *  silent channel rather than resurrecting the retired
     *  "alpr_alerts" channel. */
    var soundChannelProvider: ((Context) -> String)? = null

    fun init(ctx: Context) {
        appCtx = ctx.applicationContext ?: ctx
        createChannels(appCtx!!)
        postFn = { post -> realPost(appCtx!!, post) }
        synchronized(lock) { loadLocked() }
    }

    /** Test-only load through [testIo]. */
    internal fun loadForTest() {
        synchronized(lock) { loadLocked() }
    }

    private fun storeFile(): File? =
        appCtx?.let { File(it.filesDir, STORE_FILE) }

    private fun readStore(): String? {
        testIo?.let { return it.read() }
        val f = storeFile() ?: return null
        return try { if (f.exists()) f.readText(Charsets.UTF_8)
        else null } catch (_: Exception) { null }
    }

    private fun writeStore(json: String) {
        val io = testIo
        if (io != null) { io.write(json); return }
        try { storeFile()?.writeText(json, Charsets.UTF_8) }
        catch (_: Exception) {}
    }

    private fun loadLocked() {
        regs.clear(); pairs.clear(); pending.clear()
        fixesCount.clear(); lastAlertAt.clear()
        try {
            val raw = readStore() ?: return
            val o = JSONObject(raw)
            val ra = o.optJSONObject("regs") ?: JSONObject()
            val rk = ra.keys()
            while (rk.hasNext()) {
                val id = rk.next(); val j = ra.getJSONObject(id)
                regs[id] = Registration(
                    id, j.optString("family"), j.optString("layer"),
                    j.optString("copy", "camera"),
                    j.optInt("radiusM", DEFAULT_RADIUS_M),
                    j.optBoolean("gate", true),
                    j.optDouble("minSpeed", DEFAULT_MIN_SPEED_MS),
                    j.optLong("cooldownS", DEFAULT_COOLDOWN_S),
                    j.optBoolean("sound", true),
                    j.optLong("at", 0))
            }
            val pa = o.optJSONObject("pairs") ?: JSONObject()
            val pk = pa.keys()
            while (pk.hasNext()) {
                val k = pk.next(); val j = pa.getJSONObject(k)
                pairs[k] = PairState(j.optString("s", "ARMED"),
                    j.optLong("lastAlert", 0),
                    if (j.has("lastDist")) j.optDouble("lastDist") else null)
            }
            val pe = o.optJSONObject("pending") ?: JSONObject()
            val ek = pe.keys()
            while (ek.hasNext()) {
                val id = ek.next(); val arr = pe.getJSONArray(id)
                val q = ArrayDeque<AlertEvent>()
                for (i in 0 until arr.length()) {
                    val e = arr.getJSONObject(i)
                    q.addLast(AlertEvent(e.optString("point"),
                        e.optDouble("dist"), e.optLong("t"),
                        e.optInt("count", 1)))
                }
                if (q.isNotEmpty()) pending[id] = q
            }
            val st = o.optJSONObject("stats") ?: JSONObject()
            val sk = st.keys()
            while (sk.hasNext()) {
                val id = sk.next(); val j = st.getJSONObject(id)
                fixesCount[id] = j.optLong("fixes", 0)
                lastAlertAt[id] = j.optLong("lastAlert", 0)
            }
        } catch (_: Exception) {
            regs.clear(); pairs.clear(); pending.clear()
            fixesCount.clear(); lastAlertAt.clear()
        }
    }

    private fun saveLocked() {
        try {
            val ra = JSONObject()
            for ((id, r) in regs) ra.put(id, JSONObject()
                .put("family", r.family).put("layer", r.layerId)
                .put("copy", r.copy).put("radiusM", r.radiusM)
                .put("gate", r.headingGate).put("minSpeed", r.minSpeedMs)
                .put("cooldownS", r.cooldownS).put("sound", r.sound)
                .put("at", r.registeredAt))
            val pa = JSONObject()
            for ((k, st) in pairs) {
                val j = JSONObject().put("s", st.s)
                    .put("lastAlert", st.lastAlert)
                st.lastDist?.let { j.put("lastDist", it) }
                pa.put(k, j)
            }
            val pe = JSONObject()
            for ((id, q) in pending) {
                val arr = JSONArray()
                for (e in q) arr.put(JSONObject()
                    .put("point", e.pointId).put("dist", e.distM)
                    .put("t", e.t).put("count", e.count))
                pe.put(id, arr)
            }
            val st = JSONObject()
            for (id in (fixesCount.keys + lastAlertAt.keys)) st.put(id,
                JSONObject().put("fixes", fixesCount[id] ?: 0)
                    .put("lastAlert", lastAlertAt[id] ?: 0))
            writeStore(JSONObject().put("regs", ra).put("pairs", pa)
                .put("pending", pe).put("stats", st).toString())
        } catch (_: Exception) {}
    }

    // ---------- registration (§6.3) ----------

    /** Create or replace an app's watch. Re-registering (a settings
     *  change rides this path) re-baselines silently (§7.2). */
    fun register(appId: String, family: String, layerId: String,
                 copy: String, radiusM: Int, headingGate: Boolean,
                 minSpeedMs: Double, cooldownS: Long, sound: Boolean) {
        synchronized(lock) {
            regs[appId] = Registration(
                appId, family, layerId, copy,
                radiusM.coerceIn(100, 2000), headingGate,
                minSpeedMs.coerceAtLeast(0.0),
                cooldownS.coerceAtLeast(0L), sound, nowMs())
            baselinePending.add(appId)
            saveLocked()
        }
    }

    fun unregister(appId: String) {
        synchronized(lock) {
            regs.remove(appId)
            baselinePending.remove(appId)
            saveLocked()
        }
    }

    fun registration(appId: String): Registration? =
        synchronized(lock) { regs[appId] }

    fun registrations(): List<Registration> =
        synchronized(lock) { regs.values.toList() }

    fun anyRegistered(): Boolean = synchronized(lock) { regs.isNotEmpty() }

    /** Silent re-baseline (§7.2): the next fix for this app derives
     *  pair states without alerting. Called on pack updates and by
     *  the service on start. */
    fun baseline(appId: String) {
        synchronized(lock) { if (appId in regs) baselinePending.add(appId) }
    }

    fun baselineAll() {
        synchronized(lock) { baselinePending.addAll(regs.keys) }
    }

    /** App removal (§6.1): registrations, pair state, queued
     *  events, and stats die with the app's data. */
    fun forgetApp(appId: String) {
        synchronized(lock) {
            regs.remove(appId)
            pairs.keys.removeAll { it.startsWith("$appId|") }
            pending.remove(appId)
            fixesCount.remove(appId)
            lastAlertAt.remove(appId)
            baselinePending.remove(appId)
            sinks.remove(appId)
            saveLocked()
        }
    }

    fun state(appId: String): StateView = synchronized(lock) {
        StateView(appId in regs, permission(),
            fixesCount[appId] ?: 0,
            (lastAlertAt[appId] ?: 0) / 1000,
            if (unitsMetric()) "metric" else "imperial")
    }

    /** "background" / "foreground" / "none" (§6.4): background
     *  location granted, foreground-only, or no location at all.
     *  Pre-Android-10, fine location IS background location. */
    fun permission(): String {
        val ctx = appCtx ?: return "none"
        fun granted(p: String): Boolean =
            Build.VERSION.SDK_INT < 23 ||
                ctx.checkSelfPermission(p) == PackageManager.PERMISSION_GRANTED
        if (!granted(Manifest.permission.ACCESS_FINE_LOCATION))
            return "none"
        if (Build.VERSION.SDK_INT < 29) return "background"
        return if (granted(Manifest.permission.ACCESS_BACKGROUND_LOCATION))
            "background" else "foreground"
    }

    // ---------- session delivery (§6.1: receipts, not the path) ----------

    fun bindSession(appId: String, sink: (AlertEvent) -> Unit) {
        synchronized(lock) { sinks[appId] = sink }
    }

    fun unbindSession(appId: String) {
        synchronized(lock) { sinks.remove(appId) }
    }

    /** Hand the queued events to a session that just subscribed
     *  (alert.on_alert) and clear the queue. */
    fun drainPending(appId: String): List<AlertEvent> = synchronized(lock) {
        val q = pending.remove(appId) ?: return emptyList()
        saveLocked()
        q.toList()
    }

    // ---------- evaluation ----------

    /** One phone fix (§7.1): stale fixes (> 30 s old at evaluation
     *  time) and null positions never reach the evaluator. Called
     *  by the alert service and by the activity's own GPS listener
     *  (the foreground path); pair state makes a duplicate fix
     *  harmless. */
    fun onFix(f: Fix) {
        val now = nowMs()
        if (now - f.timeMs > STALE_FIX_MS) return
        synchronized(lock) {
            if (regs.isEmpty()) return
            var nearest: Double? = null
            for (reg in regs.values.toList()) {
                val n = evaluateRegLocked(reg, f, now)
                if (n != null && (nearest == null || n < nearest))
                    nearest = n
            }
            lastNearestM = nearest
            saveLocked()
        }
    }

    private fun evaluateRegLocked(reg: Registration, f: Fix,
                                  now: Long): Double? {
        fixesCount[reg.appId] = (fixesCount[reg.appId] ?: 0) + 1
        val u = f.accM ?: Double.MAX_VALUE / 2 // no accuracy: cannot prove
        val b = band(reg.radiusM, u)
        val reach = reg.radiusM + b + CLUSTER_M
        // Candidate points: pack tiles in the fix's cell neighborhood
        // (0.5° cells dwarf the 2 km max radius; ±1 cell covers the
        // borders) + marks, deduped by id.
        val byId = LinkedHashMap<String, MapLayers.PackPoint>()
        val packs = MapLayers.installedPacks(reg.appId)
            .filter { MapLayers.familyMember(reg.family, it.packId) }
        val (cgx, cgy) = MapLayers.cellOf(f.lat, f.lon)
        for (p in packs) for (gx in (cgx - 1)..(cgx + 1))
            for (gy in (cgy - 1)..(cgy + 1))
                for (pt in MapLayers.loadTile(p, gx, gy))
                    if (pt.id !in byId) byId[pt.id] = pt
        for (mk in MapLayers.marks(reg.appId, reg.layerId))
            if (mk.pointId !in byId)
                byId[mk.pointId] = MapLayers.PackPoint(
                    mk.pointId, mk.lat, mk.lon)
        val baselining = reg.appId in baselinePending
        var nearest: Double? = null
        val alerting = mutableListOf<Pair<MapLayers.PackPoint, Double>>()
        for (pt in byId.values) {
            val dist = MapLayers.distMeters(f.lat, f.lon, pt.lat, pt.lon)
            if (nearest == null || dist < nearest) nearest = dist
            if (dist > reach) continue
            val key = "${reg.appId}|${pt.id}"
            val st = pairs.getOrPut(key) { PairState() }
            val muted = MapLayers.isMuted(
                reg.appId, reg.layerId, pt.id, pt.lat, pt.lon)
            if (baselining) {
                // §7.2 baseline: derive state from this fix, never
                // alert — being inside when alerts arm is not an
                // approach.
                st.s = if (dist <= reg.radiusM) "ALERTED" else "ARMED"
                st.lastDist = dist
                continue
            }
            val closing = st.lastDist != null && dist < st.lastDist!!
            val gateOk = if (!reg.headingGate) true
                else f.courseDeg != null && closing &&
                    angleDiff(MapLayers.bearingDeg(
                        f.lat, f.lon, pt.lat, pt.lon),
                        f.courseDeg) <= 45.0
            val approachOk = !muted &&
                (f.speedMs ?: 0.0) >= reg.minSpeedMs && gateOk
            val res = evalPair(st.s, reg.radiusM, dist, u, approachOk,
                reg.cooldownS * 1000, st.lastAlert, now)
            st.s = res.s
            st.lastDist = dist
            if (res.alert) {
                st.lastAlert = now
                alerting.add(pt to dist)
            }
        }
        if (baselining) baselinePending.remove(reg.appId)
        if (alerting.isNotEmpty()) fireClustersLocked(reg, alerting, now)
        return nearest
    }

    /** Group one fix's alerting cameras into ≤50 m clusters (§7.4)
     *  and fire one notification per cluster, nearest first. Every
     *  member already took its own cooldown in the pair loop. */
    private fun fireClustersLocked(
        reg: Registration,
        alerting: List<Pair<MapLayers.PackPoint, Double>>, now: Long) {
        val sorted = alerting.sortedBy { it.second }
        val used = BooleanArray(sorted.size)
        for (i in sorted.indices) {
            if (used[i]) continue
            val (seed, seedDist) = sorted[i]
            val members = mutableListOf(seed)
            used[i] = true
            for (j in (i + 1) until sorted.size) {
                if (used[j]) continue
                val other = sorted[j].first
                if (MapLayers.distMeters(seed.lat, seed.lon,
                        other.lat, other.lon) <= CLUSTER_M) {
                    members.add(other); used[j] = true
                }
            }
            val count = members.size
            val title = if (count == 1) "ALPR Camera Ahead"
                else "$count ALPR Cameras Ahead"
            val body = (if (count == 1) "Camera in " else "Cameras in ") +
                fmtDist(seedDist) + "."
            postFn(AlertPost(reg.appId, title, body, reg.sound,
                seed.lat, seed.lon, reg.layerId, count, seedDist))
            MapLayers.appendLog(reg.appId,
                "$title — ${fmtDist(seedDist)}")
            lastAlertAt[reg.appId] = now
            val ev = AlertEvent(seed.id, seedDist, now, count)
            val sink = synchronized(lock) { sinks[reg.appId] }
            if (sink != null) sink(ev) else {
                val q = pending.getOrPut(reg.appId) { ArrayDeque() }
                q.addLast(ev)
                while (q.size > PENDING_CAP) q.removeFirst()
            }
        }
    }

    // ---------- service sync ----------

    /** Start the location foreground service when any registration
     *  exists, stop it when none do (§6.2: one service). Safe to
     *  call from anywhere; a no-op before init(). */
    fun syncService() {
        val ctx = appCtx ?: return
        if (anyRegistered()) AlprAlertService.start(ctx)
        else AlprAlertService.stop(ctx)
    }

    // ---------- notifications (device side) ----------

    private fun createChannels(ctx: Context) {
        val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE)
            as NotificationManager
        // 0.9.74: the sounding channel is SoundSys's "flock"
        // category channel now (see soundChannelProvider) — the old
        // "alpr_alerts" channel is retired and deleted by
        // MainActivity's channel pass. The silent twin stays.
        val silent = NotificationChannel(
            "alpr_alerts_silent", "ALPR Camera Alerts (silent)",
            NotificationManager.IMPORTANCE_DEFAULT)
        silent.setSound(null, null)
        silent.enableVibration(false)
        silent.setVibrationPattern(null)
        nm.createNotificationChannel(silent)
        // 0.9.74: this is the foreground-service channel (the
        // ongoing "watching is on" notification AlprAlertService
        // posts) — it never carried an alert. Its old name,
        // "Proximity Alerts", said it did; re-creating the channel
        // with the same id updates the display name in place.
        val svc = NotificationChannel(
            "alpr_service", "Camera Watch Service",
            NotificationManager.IMPORTANCE_LOW)
        svc.setSound(null, null)
        svc.enableVibration(false)
        svc.setVibrationPattern(null)
        nm.createNotificationChannel(svc)
    }

    /** The Outpost logo as a bitmap from the vector (ic_logo_outpost)
     *  — the notification large icon, rendered like LinkService's. */
    private fun logoBitmap(ctx: Context, px: Int): android.graphics.Bitmap? =
        try {
            val d = ctx.resources.getDrawable(
                ctx.resources.getIdentifier(
                    "ic_logo_outpost", "drawable", ctx.packageName), null)
            val b = android.graphics.Bitmap.createBitmap(
                px, px, android.graphics.Bitmap.Config.ARGB_8888)
            val cv = android.graphics.Canvas(b)
            d.setBounds(0, 0, px, px); d.draw(cv); b
        } catch (_: Exception) { null }

    private fun realPost(ctx: Context, post: AlertPost) {
        if (Build.VERSION.SDK_INT >= 33 &&
            ctx.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) !=
                PackageManager.PERMISSION_GRANTED) return
        // §10: tapping the alert opens the core map centered on the
        // camera with the layer switched on.
        val intent = Intent(ctx, MainActivity::class.java).apply {
            putExtra("alpr_lat", post.lat)
            putExtra("alpr_lon", post.lon)
            putExtra("alpr_app", post.appId)
            putExtra("alpr_layer", post.layerId)
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or
                Intent.FLAG_ACTIVITY_CLEAR_TOP
        }
        val seq = notifSeq++
        val pi = PendingIntent.getActivity(ctx, 910_000 + (seq % 1000),
            intent, PendingIntent.FLAG_UPDATE_CURRENT or
                PendingIntent.FLAG_IMMUTABLE)
        val n = Notification.Builder(ctx,
                if (post.sound)
                    soundChannelProvider?.invoke(ctx)
                        ?: "alpr_alerts_silent"
                else "alpr_alerts_silent")
            .setSmallIcon(ctx.resources.getIdentifier(
                "ic_stat_tower", "drawable", ctx.packageName))
            .setLargeIcon(logoBitmap(ctx, 256))
            .setContentTitle(post.title)
            .setContentText(post.body)
            .setStyle(Notification.BigTextStyle().bigText(post.body))
            .setContentIntent(pi)
            .setAutoCancel(true)
            .build()
        (ctx.getSystemService(Context.NOTIFICATION_SERVICE)
            as NotificationManager).notify(920_000 + (seq % 10_000), n)
    }

    /** Test-only reset (the harness): all in-memory state. */
    internal fun resetForTest() {
        synchronized(lock) {
            regs.clear(); pairs.clear(); pending.clear()
            fixesCount.clear(); lastAlertAt.clear()
            baselinePending.clear(); sinks.clear()
            lastNearestM = null
        }
    }
}
