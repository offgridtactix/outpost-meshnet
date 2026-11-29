package com.offgridtactix.outpost

import android.app.Notification
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder

/**
 * Persistent connection notification (0.9.10, item H).
 *
 * A same-process foreground service started when a radio link comes up
 * and stopped when it goes down. It protects the process (and with it
 * the BLE link) while the UI is backgrounded, and posts the persistent
 * notification the owner asked for — modeled on the stock Meshtastic
 * app's expanded stats, plus the gaps: radio battery % + voltage, GPS
 * state, check-in state, last message, unread count.
 *
 * HONEST LIMIT: heap and TX/RX packet totals are NOT exposed by the
 * radio — they are omitted, never faked. Nodes online/total counts
 * mesh nodes heard in the last 2 hours as "online" (the app's only
 * honest liveness signal).
 *
 * MainActivity owns the data: it writes [snapshot] and calls
 * [refresh] on state changes; its 1-second tick also refreshes on a
 * throttle. The Disconnect action routes back through
 * [onDisconnectRequest], which MainActivity wires to its own
 * disconnect path — the ONLY ways a connection ends are that action
 * and the in-app DISCONNECT button.
 */
class LinkService : Service() {

    data class Snapshot(
        val nodeName: String,
        val transport: String,
        val batteryPct: Int?,
        val voltage: Double?,
        val nodesOnline: Int,
        val nodesTotal: Int,
        val uptimeSec: Long?,
        val chUtil: Float?,
        val airTx: Float?,
        val gpsText: String,
        val checkinText: String,
        val lastMsgText: String,
        val unread: Int
    )

    companion object {
        const val NOTIF_ID = 4200
        const val ACTION_DISCONNECT = "com.offgridtactix.outpost.LINK_DISCONNECT"

        @Volatile var snapshot: Snapshot? = null
        @Volatile var onDisconnectRequest: (() -> Unit)? = null

        fun start(ctx: Context) {
            val i = Intent(ctx, LinkService::class.java)
            try {
                if (Build.VERSION.SDK_INT >= 26) ctx.startForegroundService(i)
                else ctx.startService(i)
            } catch (_: Exception) {}
        }

        /** Re-post the notification with the current snapshot. */
        fun refresh(ctx: Context) {
            try { ctx.startService(Intent(ctx, LinkService::class.java)) }
            catch (_: Exception) {}
        }

        fun stop(ctx: Context) {
            try { ctx.stopService(Intent(ctx, LinkService::class.java)) }
            catch (_: Exception) {}
        }
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_DISCONNECT) {
            onDisconnectRequest?.invoke()
            stopSelf()
            return START_NOT_STICKY
        }
        // 0.9.40: no snapshot = no proven connection. A snapshot is
        // written only while the link is verifiably up, so a service
        // restart (system, process death) with none on hand must NOT
        // resurrect a generic "Connected · radio" notification —
        // exactly the stale posting field-reported on 2026-10-29.
        // NOT_STICKY as well: a killed service stays dead until the
        // app starts it again on a real link-up.
        if (snapshot == null) {
            stopSelf()
            return START_NOT_STICKY
        }
        val n = buildNotification()
        try {
            if (Build.VERSION.SDK_INT >= 34)
                startForeground(NOTIF_ID, n,
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
            else startForeground(NOTIF_ID, n)
        } catch (_: Exception) {
            // Foreground start can be refused from some background
            // states; the link itself is unaffected.
            try { startForeground(NOTIF_ID, n) } catch (_: Exception) {}
        }
        return START_NOT_STICKY
    }

    /** The Outpost logo as a bitmap rendered from the vector
     *  (ic_logo_outpost, 0.9.31) at [px] — the notification large
     *  icon takes a Bitmap, but it is no longer decoded from the
     *  launcher PNG raster. */
    private fun logoBitmap(px: Int): android.graphics.Bitmap? = try {
        val d = resources.getDrawable(
            resources.getIdentifier("ic_logo_outpost", "drawable", packageName), null)
        val b = android.graphics.Bitmap.createBitmap(
            px, px, android.graphics.Bitmap.Config.ARGB_8888)
        val cv = android.graphics.Canvas(b)
        d.setBounds(0, 0, px, px); d.draw(cv); b
    } catch (_: Exception) { null }

    private fun buildNotification(): Notification {
        val s = snapshot
        val name = s?.nodeName?.ifBlank { "radio" } ?: "radio"
        val open = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or
                Intent.FLAG_ACTIVITY_CLEAR_TOP
        }
        val openPi = PendingIntent.getActivity(this, 0, open,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
        val disc = Intent(this, LinkService::class.java)
            .setAction(ACTION_DISCONNECT)
        val discPi = PendingIntent.getService(this, 1, disc,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)

        // Collapsed line: Batt · Nodes · ChUtil.
        val collapsed = mutableListOf<String>()
        s?.batteryPct?.let { collapsed.add("Batt ${battPct(it)}%") }
        if (s != null) collapsed.add("Nodes ${s.nodesOnline}/${s.nodesTotal}")
        s?.chUtil?.let { collapsed.add("ChUtil ${"%.0f".format(it)}%") }

        // Expanded body: the full stat set, one fact per line, only
        // facts the radio actually reported.
        val lines = mutableListOf<String>()
        lines.add("Powered · connected via ${s?.transport ?: "BLE"}")
        if (s != null) lines.add("Nodes online: ${s.nodesOnline} of ${s.nodesTotal}")
        s?.uptimeSec?.let { lines.add("Radio uptime: ${durText(it * 1000)}") }
        if (s?.chUtil != null || s?.airTx != null) {
            val parts = mutableListOf<String>()
            s.chUtil?.let { parts.add("ChUtil ${"%.1f".format(it)}%") }
            s.airTx?.let { parts.add("AirTX ${"%.1f".format(it)}%") }
            lines.add(parts.joinToString(" · "))
        }
        if (s != null) {
            val batt = mutableListOf<String>()
            s.batteryPct?.let { batt.add("${battPct(it)}%") }
            s.voltage?.let { batt.add("%.2f V".format(it)) }
            if (batt.isNotEmpty()) lines.add("Radio battery: " + batt.joinToString(" · "))
            lines.add("GPS: ${s.gpsText}")
            lines.add("Check-in: ${s.checkinText}")
            if (s.lastMsgText.isNotBlank()) lines.add("Last message: ${s.lastMsgText}")
            if (s.unread > 0) lines.add("Unread: ${s.unread}")
        }

        return Notification.Builder(this, "connection_status")
            .setOnlyAlertOnce(true)
            // 0.9.14: the Outpost tower mark, like every notification.
            // No R class in this build pipeline — ids resolve by name.
            .setSmallIcon(resources.getIdentifier(
                "ic_stat_tower", "drawable", packageName))
            .setLargeIcon(logoBitmap(256))
            .setContentTitle("Outpost: Connected · $name")
            .setContentText(collapsed.joinToString(" · "))
            .setStyle(Notification.BigTextStyle().bigText(lines.joinToString("\n")))
            .setContentIntent(openPi)
            .addAction(0, "Disconnect", discPi)
            .setOngoing(true)
            .build()
    }

    private fun durText(ms: Long): String {
        val sec = (ms / 1000).coerceAtLeast(0)
        return when {
            sec < 60 -> "${sec}s"
            sec < 3600 -> "%d:%02d".format(sec / 60, sec % 60)
            else -> "%d:%02d:%02d".format(sec / 3600, (sec % 3600) / 60, sec % 60)
        }
    }
}
