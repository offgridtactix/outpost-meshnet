package com.offgridtactix.outpost

import android.app.AlarmManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.os.Build

/**
 * Check-ins (0.9.10 redesign — owner model, 2026-10-22).
 *
 * The scheduler is a REMINDER ONLY: at each due time it posts a chime +
 * notification ("Time to check in", with a Check In action) and
 * transmits NOTHING. A check-in only ever leaves the device three ways:
 *
 *  1. A human taps Check In (manual) — OVL1:OK.
 *  2. The AUTO CHECK-IN BUDGET: if a check-in is still missing after
 *     the grace period, the device may auto-send OVL1:OK:AUTO — at
 *     most N times in a row (N configurable, HARD CAP 3; room policy
 *     may tighten to 0–3, never above). Any manual check-in resets
 *     the budget.
 *  3. The ALERT: budget exhausted AND another miss past grace → a
 *     loud local warning, then 10 minutes later OVL1:OVERDUE to the
 *     same scope, carrying "has not checked in since <time>", the
 *     profile, last position, and the MOVEMENT STATE. Movement never
 *     vetoes an alert — it is reported. A posture setting exists
 *     (default: alert anyway); "hold while moving" grants ONE extra
 *     grace cycle per due when the device moved recently.
 *
 * Manual sends, auto sends, and alerts all route by the ONE chosen
 * scope: everyone (channel 0 + every room channel) / specific rooms /
 * friends only / favorites only / direct nodes. People-scopes fan out
 * as addressed DMs. Scope membership (friends/favorites/rooms) is
 * resolved by MainActivity into a persisted target snapshot
 * ([refreshTargets]) so background alarms can send without the UI.
 *
 * AlarmManager chain (like Overdue) so the schedule survives Doze and
 * process death. A reboot clears alarms — MainActivity re-arms via
 * [resync].
 */
object Checkin {
    const val ACTION_TICK = "com.offgridtactix.outpost.CHECKIN_TICK"
    const val ACTION_GRACE = "com.offgridtactix.outpost.CHECKIN_GRACE"
    const val ACTION_ALERT = "com.offgridtactix.outpost.CHECKIN_ALERT"
    private const val PREFS = "overland_checkin"
    private const val ROOM_PREFS = "overland_checkin_rooms"
    private const val REQ_TICK = 2001
    private const val REQ_GRACE = 2002
    private const val REQ_ALERT = 2003
    const val HARD_CAP = 3
    const val WARN_MS = 10 * 60 * 1000L

    /** The interval ladder (minutes): 15m … 24h. */
    val INTERVALS = listOf(15, 30, 60, 120, 180, 360, 720, 1440)
    /** Grace ladder (minutes). */
    val GRACES = listOf(5, 10, 15, 30, 60, 120)

    data class Policy(val intervalMin: Int, val graceMin: Int,
                      val budget: Int, val posture: String)

    private fun prefs(ctx: Context) =
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
    private fun roomPrefs(ctx: Context) =
        ctx.getSharedPreferences(ROOM_PREFS, Context.MODE_PRIVATE)

    // ---------- check-in message texts (0.9.62) ----------
    // The chooser list a human picks from when they tap Check-In.
    // WIRE REALITY: the frozen OVL1 format's OK packet carries no
    // text (OVL1:OK / OVL1:OK:AUTO, exact-match parsed by every
    // client), so the chosen text rides the format's existing
    // text mechanism — a plain OVL1:MSG to the same scope, sent
    // right after the OK. These strings are local data only; the
    // format never changes. Mundane status texts by design —
    // nothing SOS-flavored lives here.

    /** Factory defaults, restored by resetTexts. */
    val DEFAULT_TEXTS = listOf(
        "All good here.",
        "Set up at camp.",
        "On the move.",
        "Stopping for the night.",
        "At the meetup point.",
        "Running a bit behind, but fine.")

    private const val TEXTS_KEY = "checkin_texts"
    /** Cap on saved entries (the chooser stays one screen). */
    const val MAX_TEXTS = 12
    /** Cap per entry — the OVL1 MSG wire cap. */
    const val MAX_TEXT_LEN = 140

    /** The saved chooser list; factory defaults until edited. */
    fun texts(ctx: Context): List<String> {
        val raw = prefs(ctx).getString(TEXTS_KEY, null) ?: return DEFAULT_TEXTS
        return try {
            val arr = org.json.JSONArray(raw)
            val out = mutableListOf<String>()
            for (i in 0 until arr.length()) {
                val s = arr.optString(i, "").trim()
                if (s.isNotEmpty()) out.add(s.take(MAX_TEXT_LEN))
            }
            out.take(MAX_TEXTS)
        } catch (e: Exception) { DEFAULT_TEXTS }
    }

    fun setTexts(ctx: Context, list: List<String>) {
        val clean = list.map { it.trim().take(MAX_TEXT_LEN) }
            .filter { it.isNotEmpty() }.distinct().take(MAX_TEXTS)
        val arr = org.json.JSONArray()
        clean.forEach { arr.put(it) }
        prefs(ctx).edit().putString(TEXTS_KEY, arr.toString()).apply()
    }

    fun resetTexts(ctx: Context) {
        prefs(ctx).edit().remove(TEXTS_KEY).apply()
    }

    // ---------- global settings ----------

    fun isOn(ctx: Context): Boolean = prefs(ctx).getBoolean("on", false)
    fun intervalMin(ctx: Context): Int = prefs(ctx).getInt("min", 60)
    /** Legacy single-channel accessor (pre-0.9.10 scope). */
    fun channel(ctx: Context): Int = prefs(ctx).getInt("ch", 0)
    fun graceMin(ctx: Context): Int = prefs(ctx).getInt("grace", 30)
    fun budget(ctx: Context): Int =
        prefs(ctx).getInt("budget", 1).coerceIn(0, HARD_CAP)
    fun posture(ctx: Context): String =
        prefs(ctx).getString("posture", "alert") ?: "alert"

    fun globalPolicy(ctx: Context) =
        Policy(intervalMin(ctx), graceMin(ctx), budget(ctx), posture(ctx))

    fun setGlobal(ctx: Context, intervalMin: Int, graceMin: Int,
                  budget: Int, posture: String) {
        prefs(ctx).edit()
            .putInt("min", intervalMin)
            .putInt("grace", graceMin)
            .putInt("budget", budget.coerceIn(0, HARD_CAP))
            .putString("posture", posture)
            .apply()
    }

    // ---------- scope ----------

    /** "everyone" | "rooms" | "friends" | "favorites" | "direct". */
    fun scopeType(ctx: Context): String {
        val t = prefs(ctx).getString("scopeType", null)
        if (t != null) return t
        // Legacy installs carried a single channel — treat it as rooms.
        return if (prefs(ctx).contains("ch")) "rooms" else "everyone"
    }
    fun scopeRooms(ctx: Context): Set<Int> {
        val raw = prefs(ctx).getString("scopeRooms", null)
        if (raw != null) return raw.split(",").mapNotNull { it.trim().toIntOrNull() }.toSet()
        return if (prefs(ctx).contains("ch")) setOf(channel(ctx)) else emptySet()
    }
    fun scopeNodes(ctx: Context): Set<Long> =
        (prefs(ctx).getString("scopeNodes", "") ?: "")
            .split(",").mapNotNull { it.trim().toLongOrNull() }.toSet()

    fun setScope(ctx: Context, type: String, rooms: Set<Int>, nodes: Set<Long>) {
        prefs(ctx).edit()
            .putString("scopeType", type)
            .putString("scopeRooms", rooms.joinToString(","))
            .putString("scopeNodes", nodes.joinToString(","))
            .apply()
    }

    // ---------- room override policy ----------
    // Stored per room id; -1 / "" = unset. An override only ever
    // TIGHTENS the globals (see effectivePolicy).

    fun roomPolicy(ctx: Context, roomId: String): Policy? {
        val rp = roomPrefs(ctx)
        val min = rp.getInt("rmin_$roomId", -1)
        val grace = rp.getInt("rgrace_$roomId", -1)
        val bud = rp.getInt("rbudget_$roomId", -1)
        val pos = rp.getString("rposture_$roomId", "") ?: ""
        if (min < 0 && grace < 0 && bud < 0 && pos.isEmpty()) return null
        val g = globalPolicy(ctx)
        return Policy(
            if (min > 0) min else g.intervalMin,
            if (grace > 0) grace else g.graceMin,
            if (bud >= 0) bud.coerceIn(0, HARD_CAP) else g.budget,
            pos.ifEmpty { g.posture })
    }

    fun setRoomPolicy(ctx: Context, roomId: String, intervalMin: Int,
                      graceMin: Int, budget: Int, posture: String) {
        roomPrefs(ctx).edit()
            .putInt("rmin_$roomId", intervalMin)
            .putInt("rgrace_$roomId", graceMin)
            .putInt("rbudget_$roomId", budget.coerceIn(0, HARD_CAP))
            .putString("rposture_$roomId", posture)
            .apply()
    }

    fun clearRoomPolicy(ctx: Context, roomId: String) {
        roomPrefs(ctx).edit()
            .remove("rmin_$roomId").remove("rgrace_$roomId")
            .remove("rbudget_$roomId").remove("rposture_$roomId")
            .apply()
    }

    /** Globals tightened by the active room's policy, when one exists:
     *  shorter interval, shorter grace, smaller budget; for posture,
     *  "alert" (the fail-safe) wins over "hold". */
    fun effectivePolicy(ctx: Context, activeRoomId: String?): Policy {
        val g = globalPolicy(ctx)
        val r = activeRoomId?.let { roomPolicy(ctx, it) } ?: return g
        return Policy(
            minOf(g.intervalMin, r.intervalMin),
            minOf(g.graceMin, r.graceMin),
            minOf(g.budget, r.budget),
            if (g.posture == "alert" || r.posture == "alert") "alert" else "hold")
    }

    // ---------- target snapshot (resolved by MainActivity) ----------

    fun refreshTargets(ctx: Context, channels: List<Int>, nodes: List<Long>) {
        prefs(ctx).edit()
            .putString("tgtCh", channels.distinct().joinToString(","))
            .putString("tgtNodes", nodes.distinct().joinToString(","))
            .apply()
    }

    fun targetChannels(ctx: Context): List<Int> =
        (prefs(ctx).getString("tgtCh", "") ?: "")
            .split(",").mapNotNull { it.trim().toIntOrNull() }
    fun targetNodes(ctx: Context): List<Long> =
        (prefs(ctx).getString("tgtNodes", "") ?: "")
            .split(",").mapNotNull { it.trim().toLongOrNull() }

    /** Send one OVL1 payload to the whole scope. Broadcasts ride
     *  BleLink.sendOvl per channel; people ride addressed PRIVATE_APP
     *  DMs via BleLink.sendOvlTo. True if the radio took anything. */
    fun sendScoped(ctx: Context, payload: ByteArray): Boolean {
        var sent = false
        targetChannels(ctx).forEach { ch ->
            if (BleLink.sendOvl?.invoke(payload, ch) == true) sent = true
        }
        targetNodes(ctx).forEach { num ->
            if (BleLink.sendOvlTo?.invoke(payload, num) == true) sent = true
        }
        return sent
    }

    // ---------- chain state ----------

    fun lastCheckinMs(ctx: Context): Long = prefs(ctx).getLong("lastCheckin", 0)
    fun nextDueMs(ctx: Context): Long = prefs(ctx).getLong("nextDue", 0)
    fun consecMiss(ctx: Context): Int = prefs(ctx).getInt("consecMiss", 0)
    fun alertPending(ctx: Context): Boolean = prefs(ctx).getBoolean("alertWarned", false)
    fun overduePending(ctx: Context): Boolean = prefs(ctx).getBoolean("pendingOverdue", false)

    fun notePosition(ctx: Context, lat: Double, lon: Double) {
        prefs(ctx).edit().putFloat("lat", lat.toFloat())
            .putFloat("lon", lon.toFloat()).apply()
    }

    /** A HUMAN check-in: resets the whole chain (budget, warnings,
     *  pending alert) and re-arms the schedule from now. */
    fun noteManualCheckin(ctx: Context) {
        val p = prefs(ctx)
        val pol = effectivePolicy(ctx, null)
        p.edit()
            .putLong("lastCheckin", System.currentTimeMillis())
            .putInt("consecMiss", 0)
            .putBoolean("alertWarned", false)
            .putBoolean("pendingOverdue", false)
            .putLong("nextDue", System.currentTimeMillis() +
                pol.intervalMin * 60_000L)
            .apply()
        cancelAlert(ctx)
        arm(ctx)
    }

    // ---------- scheduling ----------

    fun setOn(ctx: Context, on: Boolean) {
        val e = prefs(ctx).edit().putBoolean("on", on)
        if (on) e.putLong("nextDue",
            System.currentTimeMillis() + intervalMin(ctx) * 60_000L)
        e.apply()
        if (on) arm(ctx) else cancelAll(ctx)
    }

    /** Legacy entry (room create/join + old callers): enable with an
     *  interval and a single-room scope. */
    fun set(ctx: Context, on: Boolean, min: Int, ch: Int) {
        prefs(ctx).edit().putInt("min", min).putInt("ch", ch).apply()
        setScope(ctx, "rooms", setOf(ch), emptySet())
        refreshTargets(ctx, listOf(ch), emptyList())
        setOn(ctx, on)
    }

    /** Re-arm after a reboot or process restart (alarms don't survive). */
    fun resync(ctx: Context) {
        if (!isOn(ctx)) return
        if (nextDueMs(ctx) <= 0) setOn(ctx, true) else arm(ctx)
    }

    private fun arm(ctx: Context) {
        if (!isOn(ctx)) return
        val due = nextDueMs(ctx)
        if (due <= 0) return
        val pol = effectivePolicy(ctx, null)
        schedule(ctx, ACTION_TICK, REQ_TICK, due)
        schedule(ctx, ACTION_GRACE, REQ_GRACE, due + pol.graceMin * 60_000L)
    }

    private fun advanceCycle(ctx: Context) {
        val pol = effectivePolicy(ctx, null)
        var due = nextDueMs(ctx) + pol.intervalMin * 60_000L
        val now = System.currentTimeMillis()
        if (due <= now) due = now + pol.intervalMin * 60_000L
        prefs(ctx).edit().putLong("nextDue", due).apply()
        arm(ctx)
    }

    private fun schedule(ctx: Context, action: String, req: Int, atMs: Long) {
        val am = ctx.getSystemService(Context.ALARM_SERVICE) as AlarmManager
        val pi = PendingIntent.getBroadcast(
            ctx, req,
            Intent(ctx, CheckinReceiver::class.java).setAction(action),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
        try {
            if (Build.VERSION.SDK_INT >= 31 && am.canScheduleExactAlarms())
                am.setExactAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, atMs, pi)
            else am.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, atMs, pi)
        } catch (_: SecurityException) {
            am.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, atMs, pi)
        }
    }

    private fun cancel(ctx: Context, action: String, req: Int) {
        val am = ctx.getSystemService(Context.ALARM_SERVICE) as AlarmManager
        val pi = PendingIntent.getBroadcast(
            ctx, req,
            Intent(ctx, CheckinReceiver::class.java).setAction(action),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
        am.cancel(pi)
    }

    private fun cancelAlert(ctx: Context) = cancel(ctx, ACTION_ALERT, REQ_ALERT)
    private fun cancelAll(ctx: Context) {
        cancel(ctx, ACTION_TICK, REQ_TICK)
        cancel(ctx, ACTION_GRACE, REQ_GRACE)
        cancelAlert(ctx)
    }

    // ---------- alarm handlers ----------

    /** Reminder due. Transmits NOTHING — a chime + notification with a
     *  Check In action. The grace alarm (armed alongside) evaluates
     *  the miss. */
    fun onTick(ctx: Context) {
        if (!isOn(ctx)) return
        val due = nextDueMs(ctx)
        if (lastCheckinMs(ctx) >= due && due > 0) { advanceCycle(ctx); return }
        notify(ctx, reminder = true,
            title = "Time to check in",
            text = "Your check-in is due. Tap Check In to send it — " +
                "nothing is sent automatically.")
    }

    /** Grace elapsed for the current due. */
    fun onGrace(ctx: Context) {
        if (!isOn(ctx)) return
        val due = nextDueMs(ctx)
        if (due <= 0 || lastCheckinMs(ctx) >= due) { advanceCycle(ctx); return }
        val pol = effectivePolicy(ctx, null)
        val p = prefs(ctx)
        when {
            consecMiss(ctx) < pol.budget -> {
                // Spend one auto check-in.
                val sent = sendScoped(ctx, Overland.buildOk(auto = true))
                if (sent) {
                    p.edit().putInt("consecMiss", consecMiss(ctx) + 1).apply()
                    advanceCycle(ctx)
                } else {
                    // No radio link — retry the evaluation shortly
                    // WITHOUT spending budget.
                    schedule(ctx, ACTION_GRACE, REQ_GRACE,
                        System.currentTimeMillis() + 10 * 60_000L)
                }
            }
            p.getBoolean("alertWarned", false) -> {
                // Warning already posted for this due; the ALERT alarm
                // owns the next step.
            }
            else -> {
                // Budget exhausted + another miss: loud local warning,
                // OVERDUE in WARN_MS unless a human checks in first.
                p.edit().putBoolean("alertWarned", true)
                    .putLong("holdUsedFor", 0).apply()
                notify(ctx, reminder = false,
                    title = "Check-in missed",
                    text = "No check-in since ${sinceText(ctx)}. " +
                        "Your check-in scope will be alerted in 10 minutes " +
                        "unless you check in.")
                schedule(ctx, ACTION_ALERT, REQ_ALERT,
                    System.currentTimeMillis() + WARN_MS)
            }
        }
    }

    /** The warning window closed with no manual check-in: OVERDUE out. */
    fun onAlert(ctx: Context) {
        if (!isOn(ctx)) return
        val due = nextDueMs(ctx)
        if (due <= 0 || lastCheckinMs(ctx) >= due) {
            prefs(ctx).edit().putBoolean("alertWarned", false).apply()
            advanceCycle(ctx); return
        }
        val pol = effectivePolicy(ctx, null)
        val p = prefs(ctx)
        // Movement posture "hold while moving": ONE extra grace cycle
        // per due when the device moved recently. The fail-safe
        // default ("alert") never reaches this branch.
        if (pol.posture == "hold" &&
            p.getLong("holdUsedFor", -1) != due &&
            System.currentTimeMillis() - Overdue.lastMoveMs(ctx) <
                pol.graceMin * 60_000L && Overdue.lastMoveMs(ctx) > 0) {
            p.edit().putLong("holdUsedFor", due)
                .putBoolean("alertWarned", false).apply()
            schedule(ctx, ACTION_GRACE, REQ_GRACE,
                System.currentTimeMillis() + pol.graceMin * 60_000L)
            return
        }
        val sent = sendScoped(ctx, buildOverdueBytes(ctx))
        if (!sent) p.edit().putBoolean("pendingOverdue", true).apply()
        p.edit().putBoolean("alertWarned", false).apply()
        advanceCycle(ctx)
    }

    /** Flush a queued OVERDUE on reconnect. True when one was sent. */
    fun flushPending(ctx: Context): Boolean {
        if (!overduePending(ctx)) return false
        val sent = sendScoped(ctx, buildOverdueBytes(ctx))
        if (sent) prefs(ctx).edit().putBoolean("pendingOverdue", false).apply()
        return sent
    }

    fun buildOverdueBytes(ctx: Context): ByteArray {
        val prof = Profiles.loadForSending(ctx)
        val pr = prefs(ctx)
        val la = pr.getFloat("lat", 0f).toDouble().takeIf { it != 0.0 }
        val lo = pr.getFloat("lon", 0f).toDouble().takeIf { it != 0.0 }
        val last = lastCheckinMs(ctx)
        return Overland.buildOverdue(prof, la, lo,
            moveState = Overdue.movementWire(ctx),
            lastCheckinSec = if (last > 0) last / 1000 else 0)
    }

    fun sinceText(ctx: Context): String {
        val last = lastCheckinMs(ctx)
        if (last <= 0) return "no check-in yet"
        return java.text.SimpleDateFormat("MMM d, h:mm a", java.util.Locale.US)
            .format(java.util.Date(last))
    }

    // ---------- notifications ----------

    /** The Outpost logo as a bitmap rendered from the vector
     *  (ic_logo_outpost, 0.9.31) at [px] — notification large
     *  icons take a Bitmap, but it is no longer decoded from the
     *  launcher PNG raster. */
    private fun logoBitmap(ctx: Context, px: Int): android.graphics.Bitmap? = try {
        val d = ctx.resources.getDrawable(
            ctx.resources.getIdentifier("ic_logo_outpost", "drawable", ctx.packageName), null)
        val b = android.graphics.Bitmap.createBitmap(
            px, px, android.graphics.Bitmap.Config.ARGB_8888)
        val cv = android.graphics.Canvas(b)
        d.setBounds(0, 0, px, px); d.draw(cv); b
    } catch (_: Exception) { null }

    private fun notify(ctx: Context, reminder: Boolean, title: String, text: String) {
        val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        nm.createNotificationChannel(NotificationChannel(
            "alerts", "Alerts", NotificationManager.IMPORTANCE_HIGH))
        val tap = Intent(ctx, MainActivity::class.java).apply {
            putExtra("open_tab", 3)
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
        }
        val tapPi = PendingIntent.getActivity(ctx, 3000, tap,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
        val ci = Intent(ctx, MainActivity::class.java).apply {
            putExtra("open_tab", 3)
            putExtra("do_checkin", true)
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
        }
        val ciPi = PendingIntent.getActivity(ctx, 3001, ci,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
        val n = Notification.Builder(ctx, "alerts")
            // 0.9.14: the Outpost tower mark, like every notification.
            // No R class in this build pipeline — ids resolve by name.
            .setSmallIcon(ctx.resources.getIdentifier(
                "ic_stat_tower", "drawable", ctx.packageName))
            .setLargeIcon(logoBitmap(ctx, 256))
            .setContentTitle(title)
            .setContentText(text)
            .setStyle(Notification.BigTextStyle().bigText(text))
            .setContentIntent(tapPi)
            .addAction(0, "Check In", ciPi)
            .setAutoCancel(true)
            .build()
        try { nm.notify(if (reminder) 3100 else 3101, n) } catch (_: Exception) {}
    }
}

/** Fires from AlarmManager even if the app process is dead. */
class CheckinReceiver : BroadcastReceiver() {
    override fun onReceive(ctx: Context, intent: Intent) {
        val c = ctx.applicationContext ?: ctx
        when (intent.action) {
            Checkin.ACTION_TICK -> Checkin.onTick(c)
            Checkin.ACTION_GRACE -> Checkin.onGrace(c)
            Checkin.ACTION_ALERT -> Checkin.onAlert(c)
        }
    }
}
