package com.offgridtactix.outpost

import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.TimeZone
import kotlin.math.*

/**
 * Sun/moon almanac computed on-device from GPS position + date.
 * No network, no dependencies.
 *
 * Solar math: low-precision solar-position algorithm (mean anomaly /
 * ecliptic longitude / declination + hour-angle events, NOAA-style).
 * An integer "julian cycle" selects the transit nearest to now; rise/set
 * events are mirrored around solar noon. Verified against a first-principles
 * GMST iteration and published sunrise/sunset tables (within ~1 min).
 * Lunar math: simple synodic phase from a known recent new moon
 * (2026-10-10 15:50 UTC); good to well under a day for years around now.
 */
object Almanac {

    data class Day(
        val sunrise: Long?,
        val sunset: Long?,
        val goldenAm: Pair<Long?, Long?>, // (start, end) morning
        val goldenPm: Pair<Long?, Long?>, // (start, end) evening
        val astroDusk: Long?,             // evening: astronomical dark begins
        val astroDawn: Long?,             // morning: astronomical dark ends
        val moonIllum: Double,            // 0..1
        val moonName: String,
        val moonPhase: Double = 0.0       // 0..1 synodic phase (0 = new);
                                          // computed all along, exposed
                                          // 0.9.61 for time.moon()
    )

    private const val SYNODIC = 29.53058867
    // New moon 2026-10-10 15:50 UTC (recent epoch keeps near-term error tiny).
    private const val REF_NEW_MOON_MS = 1791647400000L

    fun compute(lat: Double, lon: Double, nowMs: Long = System.currentTimeMillis()): Day {
        val lw = Math.toRadians(-lon) // west-negative -> observer angle
        val phi = Math.toRadians(lat)
        val d = nowMs / 86400000.0 + 2440587.5 - 2451545.0 // days since J2000.0
        // Integer cycle whose solar transit is nearest to now.
        val n = Math.round(d - 0.0009 - lw / (2 * Math.PI)).toDouble()
        // Approx transit, days since J2000.0.
        val ds = 0.0009 + lw / (2 * Math.PI) + n
        val mRad = Math.toRadians(357.5291 + 0.98560028 * ds)
        val lRad = mRad +
                Math.toRadians(1.9148) * sin(mRad) +
                Math.toRadians(0.0200) * sin(2 * mRad) +
                Math.toRadians(0.0003) * sin(3 * mRad) +
                Math.toRadians(102.9372 + 180.0)
        val dec = asin(sin(lRad) * sin(Math.toRadians(23.4397)))
        // Equation-of-time correction, in days.
        val eot = 0.0053 * sin(mRad) - 0.0069 * sin(2 * lRad)
        val jNoon = 2451545.0 + ds + eot

        // Julian date of the sun crossing hDeg; rising=true -> morning crossing
        // (mirrored around solar noon), false -> evening crossing.
        // Null when the sun never reaches that elevation (polar day/night).
        fun eventJ(hDeg: Double, rising: Boolean): Double? {
            val h = Math.toRadians(hDeg)
            val cosH = (sin(h) - sin(phi) * sin(dec)) / (cos(phi) * cos(dec))
            if (cosH < -1.0 || cosH > 1.0) return null
            val w = acos(cosH.coerceIn(-1.0, 1.0))
            val a = 0.0009 + (w + lw) / (2 * Math.PI) + n
            val jSet = 2451545.0 + a + eot
            return if (rising) jNoon - (jSet - jNoon) else jSet
        }
        fun ms(j: Double?): Long? =
            j?.let { ((it - 2440587.5) * 86400000.0).toLong() }

        val rise = ms(eventJ(-0.833, true))
        val set = ms(eventJ(-0.833, false))
        val gAmEnd = ms(eventJ(6.0, true))
        val gPmStart = ms(eventJ(6.0, false))

        var phase = ((nowMs - REF_NEW_MOON_MS) / 86400000.0 / SYNODIC) % 1.0
        if (phase < 0) phase += 1.0
        val illum = (1 - cos(2 * Math.PI * phase)) / 2
        val name = when {
            phase < 0.0339 || phase >= 0.9661 -> "New Moon"
            phase < 0.2161 -> "Waxing Crescent"
            phase < 0.2839 -> "First Quarter"
            phase < 0.4661 -> "Waxing Gibbous"
            phase < 0.5339 -> "Full Moon"
            phase < 0.7161 -> "Waning Gibbous"
            phase < 0.7839 -> "Last Quarter"
            else -> "Waning Crescent"
        }
        return Day(
            sunrise = rise, sunset = set,
            goldenAm = rise to gAmEnd,
            goldenPm = gPmStart to set,
            astroDusk = ms(eventJ(-18.0, false)),
            astroDawn = ms(eventJ(-18.0, true)),
            moonIllum = illum, moonName = name,
            moonPhase = phase
        )
    }

    private val timeFmt = SimpleDateFormat("h:mm a", Locale.US)

    /** Device-local time; "—" when the event doesn't occur (polar day/night). */
    fun fmt(ms: Long?): String =
        ms?.let { timeFmt.format(Date(it)) } ?: "—"

    fun fmtRange(r: Pair<Long?, Long?>): String =
        if (r.first == null || r.second == null) "—"
        else "${fmt(r.first)} – ${fmt(r.second)}"

    /** For tests: format in a fixed zone. */
    fun fmtIn(ms: Long?, tz: String): String =
        ms?.let {
            SimpleDateFormat("h:mm a", Locale.US)
                .apply { timeZone = TimeZone.getTimeZone(tz) }.format(Date(it))
        } ?: "—"
}
