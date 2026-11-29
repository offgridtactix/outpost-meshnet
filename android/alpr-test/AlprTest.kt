/**
 * Proximity-alert harness (ALPR-ALERTS-SPEC §6/§7, host side) —
 * drives AlprAlerts' pure core AND its full engine (registration →
 * tile candidates → gates → clusters → cooldown) with synthetic
 * position tracks on a bare JVM, against a hand-built test pack,
 * mirroring the geo-fence and map-layer harnesses.
 *
 * Cases: (a) an approach fires BEFORE the camera is reached,
 * honoring heading gate, speed floor, and alert distance — plus
 * the three negative gates (receding, too slow, course away);
 * (b) a muted camera stays silent; (c) a ≤50 m cluster produces
 * ONE alert with a count; (d) the 12 h per-camera cooldown
 * suppresses a repeat and releases after expiry; plus baseline
 * discipline, stale-fix rejection, registration persistence, and
 * the queued-delivery receipt path (§6.1).
 */
import com.offgridtactix.outpost.AlprAlerts
import com.offgridtactix.outpost.MapLayers
import java.io.File
import java.util.zip.GZIPOutputStream
import kotlin.math.cos
import kotlin.system.exitProcess

var failures = 0
var checks = 0
fun check(cond: Boolean, label: String) {
    checks++
    if (cond) println("ok: $label")
    else { failures++; println("FAIL: $label") }
}

// ---------- synthetic geography ----------
// Three camera sites on lon -75, one per latitude band:
//   lat 40: cam-a alone            (approach / cooldown / baseline)
//   lat 41: cam-b + cam-c ~37 m apart (cluster), cam-e 111 m north
//   lat 42: cam-d alone            (gate negatives, then muted)
val CAM_A = Triple("cam-a", 40.0, -75.0)
val CAM_B = Triple("cam-b", 41.0, -75.0)
val CAM_C = Triple("cam-c", 41.0003, -74.9998)
val CAM_E = Triple("cam-e", 41.0010, -75.0)
val CAM_D = Triple("cam-d", 42.0, -75.0)
val CAMS = listOf(CAM_A, CAM_B, CAM_C, CAM_E, CAM_D)

fun lonEastOf(lat: Double, lon: Double, eastM: Double): Double =
    lon + eastM / (111319.49 * cos(Math.toRadians(lat)))

var now = 1_700_000_000_000L
val posts = mutableListOf<AlprAlerts.AlertPost>()
val sinkEvents = mutableListOf<AlprAlerts.AlertEvent>()
var storeMem: String? = null

/** Feed one fix [eastM] meters east of the camera (negative =
 *  west), moving at [speed] m/s on [course], accuracy 10 m. */
fun fix(cam: Triple<String, Double, Double>, eastM: Double,
        speed: Double, course: Double) {
    AlprAlerts.onFix(AlprAlerts.Fix(
        cam.second, lonEastOf(cam.second, cam.third, eastM),
        10.0, speed, course, now))
}

/** Drive a straight east-west track past a camera, 2 s per fix. */
fun drive(cam: Triple<String, Double, Double>, fromE: Double,
          toE: Double, stepM: Double, speed: Double, course: Double) {
    var e = fromE
    val dir = if (toE < fromE) -1.0 else 1.0
    while (true) {
        fix(cam, e, speed, course)
        now += 2000
        if ((dir < 0 && e <= toE) || (dir > 0 && e >= toE)) break
        e += dir * stepM
    }
}

fun writePack(root: File) {
    val dir = File(root, "packs/flockoff/alpr-test")
    dir.mkdirs()
    File(dir, "installed.json").writeText(
        """{"id":"alpr-test","name":"ALPR Cameras — Test",""" +
        """"version":"1","cameras":${CAMS.size},"downloadedAt":1}""")
    File(dir, "pack.json").writeText(
        """{"id":"alpr-test","source":"OpenStreetMap · DeFlock"}""")
    File(dir, "overview.json").writeText("[]")
    val tiles = File(dir, "tiles"); tiles.mkdirs()
    val byCell = CAMS.groupBy { MapLayers.cellOf(it.second, it.third) }
    for ((cell, cams) in byCell) {
        val arr = cams.joinToString(",") { c ->
            """{"i":"${c.first}","a":${(c.second * 1e6).toInt()},""" +
            """"o":${(c.third * 1e6).toInt()},"k":"fixed","s":"2026-11-13"}"""
        }
        val f = File(tiles, MapLayers.tileFileName(cell.first, cell.second))
        GZIPOutputStream(f.outputStream()).use {
            it.write("[$arr]".toByteArray(Charsets.UTF_8)) }
    }
}

fun register() = AlprAlerts.register(
    "flockoff", "alpr", "cameras", "camera",
    radiusM = 300, headingGate = true, minSpeedMs = 3.0,
    cooldownS = 43200, sound = true)

fun main(args: Array<String>) {
    val base = File(args[0])                 // alpr-test dir
    val work = File(base, "work")
    work.deleteRecursively(); work.mkdirs()
    val root = File(work, "expansions")
    MapLayers.initForTest(root)
    MapLayers.sync(listOf(MapLayers.LayerDef(
        "flockoff", "Flock Off", "cameras", "ALPR Cameras", "camera",
        "alpr", listOf("kind", "source", "date"), listOf("mute"))))
    writePack(root)
    check(MapLayers.installedPacks("flockoff").size == 1,
        "test pack installed (1 pack, ${CAMS.size} cameras)")

    AlprAlerts.testIo = AlprAlerts.TestIo({ storeMem }, { storeMem = it })
    AlprAlerts.loadForTest()
    AlprAlerts.postFn = { posts.add(it) }
    AlprAlerts.nowMs = { now }
    // Deterministic units (0.9.59): metric, the behaviour every
    // original check below was written against.
    AlprAlerts.unitsMetricFn = { true }

    // ---- pure core (§7.2/§7.3 math) ----
    check(AlprAlerts.band(300, 10.0) == 30.0,
        "band: h=30 floors U=10 (B=30)")
    check(AlprAlerts.band(300, 100.0) == 100.0,
        "band: U=100 dominates h (B=100)")
    check(AlprAlerts.band(2000, 5.0) == 50.0,
        "band: h clamps at 50 for R=2000")
    check(AlprAlerts.evalPair("ARMED", 300, 270.0, 10.0, true,
        43200_000, 0, now).alert, "core: ENTER at R-B fires")
    check(!AlprAlerts.evalPair("ARMED", 300, 271.0, 10.0, true,
        43200_000, 0, now).alert, "core: 1 m outside R-B holds")
    check(!AlprAlerts.evalPair("ARMED", 300, 200.0, 10.0, false,
        43200_000, 0, now).alert, "core: gate failure holds the alert")
    check(AlprAlerts.evalPair("ARMED", 300, 200.0, 400.0, true,
        43200_000, 0, now).blocked, "core: U >= R is fuzz-blocked")
    check(AlprAlerts.evalPair("ALERTED", 300, 330.0, 10.0, true,
        43200_000, 0, now).s == "ARMED",
        "core: re-arm at R+B once cooldown expired")
    check(AlprAlerts.evalPair("ALERTED", 300, 330.0, 10.0, true,
        43200_000, now, now).s == "ALERTED",
        "core: no re-arm inside the cooldown")

    // ---- distance rendering (§11 copy; 0.9.59 units) ----
    check(AlprAlerts.fmtDist(300.0) == "300 m",
        "fmt metric: 300 m stays \"300 m\"")
    check(AlprAlerts.fmtDist(241.7) == "240 m",
        "fmt metric: 241.7 m rounds to \"240 m\" (2 sig figs)")
    check(AlprAlerts.fmtDist(1250.0) == "1.3 km",
        "fmt metric: 1250 m renders \"1.3 km\"")
    check(AlprAlerts.fmtDist(2000.0) == "2 km",
        "fmt metric: 2000 m renders \"2 km\"")
    check(AlprAlerts.state("flockoff").units == "metric",
        "state: units reports \"metric\" under the metric seam")
    AlprAlerts.unitsMetricFn = { false }
    check(AlprAlerts.fmtDist(300.0) == "980 ft",
        "fmt imperial: 300 m renders \"980 ft\"")
    check(AlprAlerts.fmtDist(304.8) == "1,000 ft",
        "fmt imperial: 304.8 m renders \"1,000 ft\" (grouped)")
    check(AlprAlerts.fmtDist(100.0) == "330 ft",
        "fmt imperial: 100 m renders \"330 ft\"")
    check(AlprAlerts.fmtDist(1900.0) == "1.2 mi",
        "fmt imperial: 1900 m renders \"1.2 mi\"")
    check(AlprAlerts.fmtDist(1609.34) == "5,280 ft",
        "fmt imperial: a hair under a mile renders \"5,280 ft\"")
    check(AlprAlerts.fmtDist(1610.0) == "1 mi",
        "fmt imperial: just over a mile renders \"1 mi\"")
    check(AlprAlerts.state("flockoff").units == "imperial",
        "state: units reports \"imperial\" under the imperial seam")
    AlprAlerts.unitsMetricFn = { true }

    // ---- (a) approach fires before the camera, gates honored ----
    register()
    drive(CAM_A, 500.0, -100.0, 43.0, speed = 10.0, course = 270.0)
    check(posts.size == 1, "(a) approach produced exactly one alert")
    check(posts.isNotEmpty() && posts[0].title == "ALPR Camera Ahead",
        "(a) single-camera title")
    check(posts.isNotEmpty() && posts[0].distM in 150.0..270.0,
        "(a) alert fired BEFORE the camera (dist ${posts.getOrNull(0)?.distM})")
    check(posts.isNotEmpty() && posts[0].lat == 40.0 &&
        posts[0].lon == -75.0,
        "(a) alert carries the camera position for the map tap")
    check(posts.isNotEmpty() && posts[0].body == "Camera in 240 m.",
        "(a) notification body renders the distance in metric " +
            "(\"${posts.getOrNull(0)?.body}\")")

    // ---- (d) cooldown: repeat approach suppressed, then released ----
    drive(CAM_A, -100.0, -500.0, 43.0, speed = 10.0, course = 270.0)
    drive(CAM_A, -500.0, 100.0, 43.0, speed = 10.0, course = 90.0)
    check(posts.size == 1,
        "(d) re-approach inside 12 h stays silent (cooldown)")
    now += 13L * 3600 * 1000
    drive(CAM_A, 100.0, 500.0, 43.0, speed = 10.0, course = 90.0)
    drive(CAM_A, 500.0, -100.0, 43.0, speed = 10.0, course = 270.0)
    check(posts.size == 2,
        "(d) after 13 h + a witnessed exit, the camera alerts again")

    // ---- gate negatives on cam-d (fresh pair) ----
    drive(CAM_D, 200.0, 600.0, 43.0, speed = 10.0, course = 90.0)
    check(posts.size == 2, "(a) receding track never alerts")
    drive(CAM_D, 600.0, -100.0, 43.0, speed = 2.0, course = 270.0)
    check(posts.size == 2, "(a) below the 3 m/s speed floor never alerts")
    drive(CAM_D, -100.0, 600.0, 43.0, speed = 10.0, course = 270.0)
    // Stop the return leg at +100: driving THROUGH the camera would
    // flip the bearing onto the course at point-blank range, which
    // is a genuine approach geometry, not a gate failure.
    drive(CAM_D, 600.0, 100.0, 43.0, speed = 10.0, course = 90.0)
    check(posts.size == 2,
        "(a) closing distance with course away (heading gate) never alerts (posts=${posts.size})")

    // ---- (b) muted camera stays silent ----
    MapLayers.setMuted("flockoff", "cameras", "cam-d", true, 42.0, -75.0)
    drive(CAM_D, 100.0, 600.0, 43.0, speed = 10.0, course = 90.0)
    drive(CAM_D, 600.0, -100.0, 43.0, speed = 10.0, course = 270.0)
    check(posts.size == 2,
        "(b) muted camera silent on a clean approach (posts=${posts.size})")

    // ---- (c) cluster: one alert, count 2; the 111 m camera apart ----
    // 30 m steps: the first ENTER fix (260 m out) still leaves
    // cam-e, 111 m off-axis, outside its own R-B (283 m away).
    drive(CAM_B, 500.0, 260.0, 30.0, speed = 10.0, course = 270.0)
    check(posts.size == 3,
        "(c) cluster approach produced ONE alert (posts=${posts.size})")
    check(posts.getOrNull(2)?.count == 2,
        "(c) cluster count is 2 (cam-b + cam-c, 37 m apart)")
    check(posts.getOrNull(2)?.title == "2 ALPR Cameras Ahead",
        "(c) cluster title names the count")

    // ---- stale fixes are ignored (§7.1) ----
    val fixesBefore = AlprAlerts.state("flockoff").fixes
    AlprAlerts.onFix(AlprAlerts.Fix(40.0, -75.0, 10.0, 10.0, 270.0,
        now - 60_000))
    check(AlprAlerts.state("flockoff").fixes == fixesBefore,
        "stale fix (>30 s old) never reaches the evaluator")

    // ---- registration persistence ----
    AlprAlerts.resetForTest()
    AlprAlerts.loadForTest()
    check(AlprAlerts.state("flockoff").registered,
        "registration survives a store reload")

    // ---- baseline discipline + queued receipts (§6.1/§7.2) ----
    // Every alert so far fired with no session bound, so all three
    // receipts are sitting in the host queue (§6.1).
    val backlog = AlprAlerts.drainPending("flockoff")
    check(backlog.size == 3,
        "receipts queue while no session runs (§6.1) (backlog=${backlog.size})")
    AlprAlerts.baseline("flockoff")
    fix(CAM_A, 100.0, speed = 10.0, course = 270.0); now += 2000
    check(posts.size == 3,
        "baseline: already inside at arm time never alerts (posts=${posts.size})")
    // The pair's last alert is minutes old in scenario time; jump
    // past the cooldown so the witnessed exit can re-arm it.
    now += 13L * 3600 * 1000
    drive(CAM_A, 100.0, 500.0, 43.0, speed = 10.0, course = 90.0)
    drive(CAM_A, 500.0, -100.0, 43.0, speed = 10.0, course = 270.0)
    check(posts.size == 4,
        "baseline: a witnessed approach after arming alerts (posts=${posts.size})")
    val queued = AlprAlerts.drainPending("flockoff")
    check(queued.size == 1 && queued[0].pointId == "cam-a",
        "the baseline approach's receipt queued alone (queued=${queued.size})")
    AlprAlerts.bindSession("flockoff") { sinkEvents.add(it) }
    now += 13L * 3600 * 1000
    drive(CAM_A, -100.0, -500.0, 43.0, speed = 10.0, course = 270.0)
    drive(CAM_A, -500.0, -100.0, 43.0, speed = 10.0, course = 90.0)
    check(sinkEvents.size == 1 && sinkEvents[0].pointId == "cam-a",
        "a running session receives the receipt directly")
    check(AlprAlerts.drainPending("flockoff").isEmpty(),
        "nothing queues behind a live session")

    // ---- imperial rendering end-to-end (0.9.59) ----
    // Fresh pairs under the imperial seam: the same physical
    // approach posts the same alert with the distance rendered in
    // feet, and the stored radius never moves — units are a
    // rendering choice, not a policy change.
    AlprAlerts.resetForTest()
    AlprAlerts.loadForTest()
    AlprAlerts.unitsMetricFn = { false }
    // The reloaded cam-a pair is ALERTED with a fresh cooldown;
    // jump past it so the witnessed exit can re-arm the pair.
    now += 13L * 3600 * 1000
    val postsBeforeImp = posts.size
    drive(CAM_A, 500.0, -100.0, 43.0, speed = 10.0, course = 270.0)
    check(posts.size == postsBeforeImp + 1,
        "imperial: the approach still fires exactly once")
    check(posts.last().body == "Camera in 790 ft.",
        "imperial: notification body renders feet " +
            "(\"${posts.last().body}\")")
    check(AlprAlerts.registration("flockoff")?.radiusM == 300,
        "imperial: the stored radius is still 300 m")
    AlprAlerts.unitsMetricFn = { true }

    println("ALPR-TEST: ${checks - failures}/$checks checks passed")
    if (failures > 0) exitProcess(1)
}
