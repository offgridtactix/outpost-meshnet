package com.offgridtactix.outpost

import android.app.Notification
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.os.Build
import android.os.Bundle
import android.os.IBinder

/**
 * The location foreground service behind host proximity alerts
 * (0.9.58, ALPR-ALERTS-SPEC §6.2/§6.4).
 *
 * One service, started while any expansion app holds an alert
 * registration ([AlprAlerts]) and stopped when the last one goes
 * away — the shared background plumbing the spec requires (the
 * geo-fence build consumes mesh positions, this consumes the
 * phone's own fixes; there is never a second location service for
 * the pair). It owns location intake ONLY: every fix is handed to
 * [AlprAlerts.onFix], which evaluates natively and posts the alert
 * notifications itself. No app code runs here.
 *
 * Intake is two-tier (§6.4 battery budget): balanced fixes while
 * no camera is within 2× the largest alert radius, high-accuracy
 * fixes inside that approach zone, and significant-change intake
 * once the phone has been still for five minutes. The persistent
 * notification is Android's rule for a location service, with the
 * spec's §11 copy.
 */
class AlprAlertService : Service() {

    companion object {
        const val NOTIF_ID = 4300

        fun start(ctx: Context) {
            val i = Intent(ctx, AlprAlertService::class.java)
            try {
                if (Build.VERSION.SDK_INT >= 26) ctx.startForegroundService(i)
                else ctx.startService(i)
            } catch (_: Exception) {
                // A foreground start can be refused from some
                // background states (Android 12+); registration
                // itself already succeeded, and the next app open
                // re-syncs. Foreground fixes still evaluate through
                // the activity's own GPS listener meanwhile.
            }
        }

        fun stop(ctx: Context) {
            try { ctx.stopService(Intent(ctx, AlprAlertService::class.java)) }
            catch (_: Exception) {}
        }
    }

    private var locMgr: LocationManager? = null
    private var listening = false
    private var tier = -1 // 0 far · 1 near · 2 parked
    private var lastMoveAt = System.currentTimeMillis()

    private val listener = object : LocationListener {
        override fun onLocationChanged(l: Location) {
            val now = System.currentTimeMillis()
            if (l.hasSpeed() && l.speed >= 1.0f) lastMoveAt = now
            AlprAlerts.onFix(AlprAlerts.Fix(
                l.latitude, l.longitude,
                if (l.hasAccuracy()) l.accuracy.toDouble() else null,
                if (l.hasSpeed()) l.speed.toDouble() else null,
                if (l.hasBearing()) l.bearing.toDouble() else null,
                if (l.time > 0) l.time else now))
            applyTier()
        }
        override fun onStatusChanged(p: String?, s: Int, e: Bundle?) {}
        override fun onProviderEnabled(p: String) {}
        override fun onProviderDisabled(p: String) {}
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        AlprAlerts.init(applicationContext)
        locMgr = getSystemService(Context.LOCATION_SERVICE)
            as? LocationManager
    }

    override fun onStartCommand(intent: Intent?, flags: Int,
                                startId: Int): Int {
        // No registrations = no reason to exist (a system restart
        // after the last unregister lands here): stay dead, like
        // LinkService's no-snapshot rule.
        if (!AlprAlerts.anyRegistered()) {
            stopSelf()
            return START_NOT_STICKY
        }
        val n = buildNotification()
        try {
            if (Build.VERSION.SDK_INT >= 34)
                startForeground(NOTIF_ID, n,
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION)
            else startForeground(NOTIF_ID, n)
        } catch (_: Exception) {
            try { startForeground(NOTIF_ID, n) } catch (_: Exception) {}
        }
        // §7.2: service start baselines every pair silently.
        AlprAlerts.baselineAll()
        if (!listening) {
            listening = true
            tier = -1
            applyTier(force = true)
        }
        return START_STICKY
    }

    override fun onDestroy() {
        try { locMgr?.removeUpdates(listener) } catch (_: Exception) {}
        listening = false
        super.onDestroy()
    }

    /** Pick the intake tier from the evaluator's nearest-camera
     *  distance and the phone's movement, and (re)subscribe only
     *  when it changes (§6.4). */
    private fun applyTier(force: Boolean = false) {
        val lm = locMgr ?: return
        val now = System.currentTimeMillis()
        val maxRadius = AlprAlerts.registrations()
            .maxOfOrNull { it.radiusM } ?: 300
        val nearest = AlprAlerts.lastNearestM
        val want = when {
            now - lastMoveAt > 5 * 60 * 1000L -> 2 // parked
            nearest != null && nearest <= 2.0 * maxRadius -> 1
            else -> 0
        }
        if (want == tier && !force) return
        tier = want
        val (minTime, minDist) = when (want) {
            1 -> 2_000L to 5f // approach zone: 1–2 s class fixes
            2 -> 60_000L to 50f // parked: significant change only
            else -> 25_000L to 25f // far: balanced-power cadence
        }
        try {
            lm.removeUpdates(listener)
            lm.requestLocationUpdates(
                LocationManager.GPS_PROVIDER, minTime, minDist, listener)
        } catch (_: Exception) {
            // No permission (revoked after registration) or no GPS:
            // the service idles; the status surface reports the
            // permission state honestly.
        }
    }

    private fun buildNotification(): Notification {
        val open = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or
                Intent.FLAG_ACTIVITY_CLEAR_TOP
        }
        val openPi = PendingIntent.getActivity(this, 2, open,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
        return Notification.Builder(this, "alpr_service")
            .setOnlyAlertOnce(true)
            .setSmallIcon(resources.getIdentifier(
                "ic_stat_tower", "drawable", packageName))
            .setContentTitle("Flock Off Alerts Are On")
            .setContentText("Warnings run in the background. " +
                "Your location never leaves this phone.")
            .setContentIntent(openPi)
            .setOngoing(true)
            .build()
    }
}
