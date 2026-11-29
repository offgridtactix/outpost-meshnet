package com.offgridtactix.outpost

import android.app.AlarmManager
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.os.Build

/**
 * Overdue check (dead-man switch).
 *
 * Arm with a return time. At deadline + 30 min grace with no check-in and no
 * significant movement, a loud local alert fires ("check in now — the convoy
 * will be notified in 10 minutes"). Ten minutes later, if still nothing, an
 * OVL1:OVERDUE packet goes out to the convoy (or primary channel).
 * Any check-in disarms the whole chain.
 *
 * AlarmManager is used instead of a Handler so the deadlines survive Doze and
 * process death. Honest caveat (see FEATURES.md): in deep Doze the system may
 * defer even setExactAndAllowWhileIdle by minutes; keep the phone awake-ish
 * and charged on critical trips. A reboot clears alarms — MainActivity
 * re-syncs on launch via resync().
 */
object Overdue {
    const val ACTION_GRACE = "com.offgridtactix.outpost.OVERDUE_GRACE"
    const val ACTION_ESCALATE = "com.offgridtactix.outpost.OVERDUE_ESCALATE"
    private const val PREFS = "overland_overdue"
    private const val REQ_GRACE = 1001
    private const val REQ_ESCALATE = 1002
    const val GRACE_MS = 30 * 60 * 1000L
    const val ESCALATE_MS = 10 * 60 * 1000L

    private fun prefs(ctx: Context) =
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    fun arm(ctx: Context, deadlineMs: Long, channel: Int) {
        prefs(ctx).edit()
            .putBoolean("armed", true)
            .putLong("deadline", deadlineMs)
            .putLong("lastActive", System.currentTimeMillis())
            .putInt("channel", channel)
            .putBoolean("pending", false)
            .apply()
        schedule(ctx, ACTION_GRACE, REQ_GRACE, deadlineMs + GRACE_MS)
    }

    fun disarm(ctx: Context) {
        prefs(ctx).edit().putBoolean("armed", false).putBoolean("pending", false).apply()
        cancel(ctx, ACTION_GRACE, REQ_GRACE)
        cancel(ctx, ACTION_ESCALATE, REQ_ESCALATE)
    }

    fun isArmed(ctx: Context): Boolean = prefs(ctx).getBoolean("armed", false)
    fun deadline(ctx: Context): Long = prefs(ctx).getLong("deadline", 0)
    fun lastActive(ctx: Context): Long = prefs(ctx).getLong("lastActive", 0)
    fun channel(ctx: Context): Int = prefs(ctx).getInt("channel", 0)
    fun isPending(ctx: Context): Boolean = prefs(ctx).getBoolean("pending", false)
    private fun setPending(ctx: Context, v: Boolean) {
        prefs(ctx).edit().putBoolean("pending", v).apply()
    }

    /** Check-in or significant movement — pushes back the "idle" clock. */
    fun markActive(ctx: Context) {
        if (isArmed(ctx)) prefs(ctx).edit().putLong("lastActive", System.currentTimeMillis()).apply()
    }

    /** Last significant movement (phone GPS, >100 m), recorded whether
     *  or not the dead-man is armed: movement is REPORTED in alerts
     *  (0.9.10 model — it never vetoes or snoozes them). */
    fun noteMovement(ctx: Context) {
        prefs(ctx).edit().putLong("lastMove", System.currentTimeMillis()).apply()
    }

    fun lastMoveMs(ctx: Context): Long = prefs(ctx).getLong("lastMove", 0)

    /** Wire form for OVERDUE `mv=`: "moving" when the device moved in
     *  the last 10 minutes, else "still:<epoch seconds of last move>",
     *  "" when movement was never observed. */
    fun movementWire(ctx: Context): String {
        val lm = lastMoveMs(ctx)
        if (lm <= 0) return ""
        return if (System.currentTimeMillis() - lm < 10 * 60_000L) "moving"
               else "still:${lm / 1000}"
    }

    /** Human form of the same state, for alert text. */
    fun movementText(ctx: Context): String {
        val lm = lastMoveMs(ctx)
        if (lm <= 0) return ""
        return if (System.currentTimeMillis() - lm < 10 * 60_000L) "Device is moving."
               else "Last moved " + java.text.SimpleDateFormat(
                   "MMM d, h:mm a", java.util.Locale.US).format(java.util.Date(lm)) + "."
    }

    /** Last known position, stored so the overdue packet has coordinates even
     *  if GPS is stale when the alarm fires. */
    fun notePosition(ctx: Context, lat: Double, lon: Double) {
        if (!isArmed(ctx)) return
        prefs(ctx).edit().putFloat("lat", lat.toFloat()).putFloat("lon", lon.toFloat()).apply()
    }

    /** Re-schedule after a reboot/process restart (alarms don't survive reboot). */
    fun resync(ctx: Context) {
        if (!isArmed(ctx)) return
        val next = deadline(ctx) + GRACE_MS
        val at = if (next < System.currentTimeMillis()) System.currentTimeMillis() + 60_000 else next
        schedule(ctx, ACTION_GRACE, REQ_GRACE, at)
    }

    fun snoozeGrace(ctx: Context) {
        schedule(ctx, ACTION_GRACE, REQ_GRACE, System.currentTimeMillis() + GRACE_MS)
    }

    fun scheduleEscalate(ctx: Context) {
        schedule(ctx, ACTION_ESCALATE, REQ_ESCALATE, System.currentTimeMillis() + ESCALATE_MS)
    }

    /** Try to flush a queued overdue broadcast (called on radio reconnect). */
    fun flushPending(ctx: Context): Boolean {
        if (!isArmed(ctx) || !isPending(ctx)) return false
        val sent = BleLink.sendOvl?.invoke(buildOverdueBytes(ctx), channel(ctx)) == true
        if (sent) setPending(ctx, false)
        return sent
    }

    fun buildOverdueBytes(ctx: Context): ByteArray {
        val p = Profiles.loadForSending(ctx)
        val pr = prefs(ctx)
        val la = pr.getFloat("lat", 0f).toDouble().takeIf { it != 0.0 }
        val lo = pr.getFloat("lon", 0f).toDouble().takeIf { it != 0.0 }
        val la2 = lastActive(ctx)
        return Overland.buildOverdue(p, la, lo,
            moveState = movementWire(ctx),
            lastCheckinSec = if (la2 > 0) la2 / 1000 else 0)
    }

    private fun schedule(ctx: Context, action: String, req: Int, atMs: Long) {
        val am = ctx.getSystemService(Context.ALARM_SERVICE) as AlarmManager
        val pi = PendingIntent.getBroadcast(
            ctx, req,
            Intent(ctx, OverdueReceiver::class.java).setAction(action),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )
        try {
            if (Build.VERSION.SDK_INT >= 31 && am.canScheduleExactAlarms())
                am.setExactAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, atMs, pi)
            else
                am.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, atMs, pi)
        } catch (_: SecurityException) {
            // SCHEDULE_EXACT_ALARM revoked — fall back to inexact.
            am.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, atMs, pi)
        }
    }

    private fun cancel(ctx: Context, action: String, req: Int) {
        val am = ctx.getSystemService(Context.ALARM_SERVICE) as AlarmManager
        val pi = PendingIntent.getBroadcast(
            ctx, req,
            Intent(ctx, OverdueReceiver::class.java).setAction(action),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )
        am.cancel(pi)
    }
}

/** Fires from AlarmManager even if the app process is dead. */
class OverdueReceiver : BroadcastReceiver() {
    override fun onReceive(ctx: Context, intent: Intent) {
        val c = ctx.applicationContext ?: ctx
        when (intent.action) {
            Overdue.ACTION_GRACE -> {
                if (!Overdue.isArmed(c)) return
                // 0.9.10 model: movement NEVER vetoes or snoozes the
                // alert — it is reported in the OVERDUE packet instead
                // (Overdue.movementWire). Past deadline + grace with no
                // check-in always warns.
                c.startActivity(Intent(c, OverdueAlertActivity::class.java).apply {
                    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                    putExtra("stage", 1)
                })
                Overdue.scheduleEscalate(c)
            }
            Overdue.ACTION_ESCALATE -> {
                if (!Overdue.isArmed(c)) return
                val sent = BleLink.sendOvl?.invoke(Overdue.buildOverdueBytes(c), Overdue.channel(c)) == true
                if (!sent) {
                    // No live radio link right now — queue it; MainActivity flushes on reconnect.
                    val p = c.getSharedPreferences("overland_overdue", Context.MODE_PRIVATE)
                    p.edit().putBoolean("pending", true).apply()
                }
                c.startActivity(Intent(c, OverdueAlertActivity::class.java).apply {
                    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                    putExtra("stage", 2)
                    putExtra("notified", sent)
                })
            }
        }
    }
}
