package com.offgridtactix.outpost

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import kotlin.math.*

/**
 * Local trip log: timestamped positions, check-ins, waypoints, SOS events.
 * Stored as JSON in SharedPreferences (capped). Exported as GPX/CSV text
 * through the Android share sheet — no file provider needed.
 */
object TripLog {
    data class Pt(val t: Long, val la: Double, val lo: Double,
                  val kind: String, val note: String)

    private const val PREFS = "overland_trip"
    private const val KEY = "points"
    private const val MAX = 2000
    private var lastPosMs = 0L
    private var lastLa = 0.0
    private var lastLo = 0.0

    private fun prefs(ctx: Context) =
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    fun isOn(ctx: Context): Boolean = prefs(ctx).getBoolean("on", true)
    fun setOn(ctx: Context, on: Boolean) {
        prefs(ctx).edit().putBoolean("on", on).apply()
    }

    /** kind ∈ POS | OK | WP | SOS. POS is throttled to ~1/min or 50 m. */
    @Synchronized
    fun log(ctx: Context, kind: String, lat: Double, lon: Double, note: String = "") {
        if (!isOn(ctx)) return
        val now = System.currentTimeMillis()
        if (kind == "POS") {
            val dt = now - lastPosMs
            val moved = distM(lastLa, lastLo, lat, lon)
            if (dt < 60_000 && moved < 50) return
            lastPosMs = now; lastLa = lat; lastLo = lon
        }
        val pts = points(ctx).toMutableList()
        pts.add(Pt(now, lat, lon, kind, note.take(40)))
        while (pts.size > MAX) pts.removeAt(0)
        save(ctx, pts)
    }

    fun points(ctx: Context): List<Pt> {
        val out = mutableListOf<Pt>()
        try {
            val arr = JSONArray(prefs(ctx).getString(KEY, "[]") ?: "[]")
            for (i in 0 until arr.length()) {
                val j = arr.getJSONObject(i)
                out.add(Pt(j.getLong("t"), j.getDouble("la"), j.getDouble("lo"),
                    j.optString("k", "POS"), j.optString("n", "")))
            }
        } catch (_: Exception) { }
        return out
    }

    fun clear(ctx: Context) {
        prefs(ctx).edit().remove(KEY).apply()
        lastPosMs = 0L
    }

    private fun save(ctx: Context, pts: List<Pt>) {
        try {
            val arr = JSONArray()
            pts.forEach { p ->
                arr.put(JSONObject().apply {
                    put("t", p.t); put("la", p.la); put("lo", p.lo)
                    put("k", p.kind); put("n", p.note)
                })
            }
            prefs(ctx).edit().putString(KEY, arr.toString()).apply()
        } catch (_: Exception) { }
    }

    private fun distM(aLa: Double, aLo: Double, bLa: Double, bLo: Double): Double {
        val r = 6371000.0
        val dLa = Math.toRadians(bLa - aLa); val dLo = Math.toRadians(bLo - aLo)
        val a = Math.sin(dLa / 2).pow(2.0) +
                Math.cos(Math.toRadians(aLa)) * Math.cos(Math.toRadians(bLa)) *
                Math.sin(dLo / 2).pow(2.0)
        return 2 * r * Math.asin(Math.sqrt(a))
    }

    fun toCsv(pts: List<Pt>): String {
        val sb = StringBuilder("time,lat,lon,kind,note\n")
        val f = java.text.SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss", java.util.Locale.US)
        pts.forEach { p ->
            sb.append("${f.format(java.util.Date(p.t))},${"%.6f".format(p.la)}," +
                "${"%.6f".format(p.lo)},${p.kind},\"${p.note.replace("\"", "'")}\"\n")
        }
        return sb.toString()
    }

    fun toGpx(pts: List<Pt>): String {
        val sb = StringBuilder()
        sb.append("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n")
        sb.append("<gpx version=\"1.1\" creator=\"Outpost\" " +
            "xmlns=\"http://www.topografix.com/GPX/1/1\">\n<trk><name>Outpost trip</name><trkseg>\n")
        val f = java.text.SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss'Z'", java.util.Locale.US)
            .apply { timeZone = java.util.TimeZone.getTimeZone("UTC") }
        pts.forEach { p ->
            sb.append("<trkpt lat=\"${"%.6f".format(p.la)}\" lon=\"${"%.6f".format(p.lo)}\">" +
                "<time>${f.format(java.util.Date(p.t))}</time>" +
                "<name>${p.kind}${if (p.note.isNotBlank()) " ${p.note}" else ""}</name></trkpt>\n")
        }
        sb.append("</trkseg></trk>\n")
        pts.filter { it.kind == "WP" }.forEach { p ->
            sb.append("<wpt lat=\"${"%.6f".format(p.la)}\" lon=\"${"%.6f".format(p.lo)}\">" +
                "<name>${p.note.ifBlank { "Waypoint" }}</name></wpt>\n")
        }
        sb.append("</gpx>\n")
        return sb.toString()
    }
}
