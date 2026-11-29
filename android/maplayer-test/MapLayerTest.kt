/**
 * MapLayers harness (ALPR-ALERTS-SPEC §17 B4/B5, host side) — drives
 * the pure + file-backed pieces of MapLayers.kt on a bare JVM
 * against the synthetic test pack (make_test_pack.py): catalog
 * datapack parse, sha256 verify-before-extract over a local HTTP
 * server, tile load, corrupt-tile quarantine, layer state, the
 * 2,000-point inline cap, mute persistence + the 25 m drift rule,
 * marks (D9), marker computation at overview / cluster / street
 * zooms, and uninstall state removal.
 */
import com.offgridtactix.outpost.MapLayers
import org.json.JSONObject
import java.io.ByteArrayInputStream
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import kotlin.system.exitProcess

var failures = 0
var checks = 0
fun check(cond: Boolean, label: String) {
    checks++
    if (cond) println("ok: $label")
    else { failures++; println("FAIL: $label") }
}

fun main(args: Array<String>) {
    val base = File(args[0])                 // maplayer-test dir
    val appsDir = File(base, "apps-test")
    val work = File(base, "work")
    work.deleteRecursively(); work.mkdirs()
    val port = args[1]
    MapLayers.initForTest(File(work, "expansions"))

    // ---- catalog datapack parse (§3.3) ----
    val catalog = JSONObject(File(appsDir, "catalog.json").readText())
    val packs = MapLayers.parseDatapacks(catalog)
    check(packs.size == 1, "catalog carries exactly the test datapack")
    val entry = packs[0]
    check(entry.id == "alpr-test" && entry.cameras == 7,
        "datapack entry fields parse (id/cameras)")
    val packFile = File(appsDir, entry.pkg)
    check(MapLayers.sha256Hex(packFile.readBytes()) == entry.sha256,
        "catalog sha256 matches the pack bytes")

    // ---- download: verify BEFORE extract (§3.3 / B4) ----
    // The sandbox blocks raw TCP from the JVM, so the transport
    // seam serves the pack bytes from disk; the code under test
    // (stream -> sha256 -> refuse-or-extract) is the production
    // path either way.
    MapLayers.urlStream = { java.io.FileInputStream(packFile) }
    fun download(e: MapLayers.DatapackEntry): Pair<Boolean, String?> {
        val latch = CountDownLatch(1)
        var res: Pair<Boolean, String?> = false to "timeout"
        MapLayers.downloadPack("flockoff", e,
            "http://127.0.0.1:$port/${e.pkg}") { ok, err ->
            res = ok to err; latch.countDown()
        }
        latch.await(30, TimeUnit.SECONDS)
        return res
    }
    val bad = entry.copy(sha256 = "0".repeat(64))
    val (okBad, errBad) = download(bad)
    check(!okBad && errBad == "checksum",
        "sha256 mismatch refuses the pack whole (got: $errBad)")
    check(MapLayers.installedPacks("flockoff").isEmpty(),
        "refused pack installed nothing")
    val (ok, err) = download(entry)
    check(ok, "verified pack downloads + installs (err: $err)")
    val installed = MapLayers.installedPacks("flockoff")
    check(installed.size == 1 && installed[0].cameras == 7,
        "installed pack reports 7 cameras")
    val pack = installed[0]

    // ---- tiles (§3.2 / §5.3) ----
    check(MapLayers.cellOf(41.72, -73.85) == (-148 to 83),
        "grid cell math: 41.72,-73.85 -> (-148, 83)")
    val tileA = MapLayers.loadTile(pack, -148, 83)
    val tileB = MapLayers.loadTile(pack, -148, 82)
    check(tileA.size == 6 && tileB.size == 1,
        "tiles load (6 + 1 cameras)")
    check(tileA[0].id == "t1" && tileA[0].kind == "fixed-alpr" &&
        Math.abs(tileA[0].lat - 41.72) < 1e-6,
        "tile record fields decode (id/kind/lat)")
    val corrupt = MapLayers.parseTile(
        ByteArrayInputStream(byteArrayOf(1, 2, 3, 4)), -148, 83)
    check(corrupt.isEmpty(), "corrupt tile quarantined to empty (B4)")
    check(pack.overview.size == 2 &&
        pack.overview.sumOf { it.count } == 7,
        "overview parses (2 cells, 7 cameras)")

    // ---- layer state + inline contract (§4.2 / §5.1) ----
    val def = MapLayers.LayerDef("flockoff", "Flock Off", "cameras",
        "ALPR Cameras", "camera", "alpr",
        listOf("kind", "source", "date"), listOf("mute"))
    val inlineDef = MapLayers.LayerDef("flockoff", "Flock Off", "pins",
        "Pins", "pin", null, emptyList(), emptyList())
    MapLayers.sync(listOf(def, inlineDef))
    check(!MapLayers.isVisible("flockoff", "cameras"),
        "datapack layer defaults OFF (§5.1)")
    MapLayers.setVisible("flockoff", "cameras", true)
    check(MapLayers.isVisible("flockoff", "cameras"),
        "layer toggle persists")
    check(MapLayers.setPoints("flockoff", "cameras",
        listOf(MapLayers.PackPoint("x", 41.7, -73.8))) == "datapack",
        "set_points on a datapack layer -> nil,\"datapack\" (B5)")
    val big = (1..2001).map { MapLayers.PackPoint("p$it", 41.7, -73.8) }
    check(MapLayers.setPoints("flockoff", "pins", big) == "cap",
        "set_points over 2,000 -> nil,\"cap\" (B5)")
    check(MapLayers.setPoints("flockoff", "pins",
        big.take(3)) == null, "set_points within cap succeeds")
    check(MapLayers.setPoints("flockoff", "nope", big.take(1)) == "layer",
        "set_points on an unknown layer -> nil,\"layer\"")
    check(MapLayers.pointCount("flockoff", "cameras") == 7,
        "datapack layer point count = downloaded cameras")
    check(MapLayers.pointCount("flockoff", "pins") == 3,
        "inline layer point count tracks set_points")

    // ---- mutes: persistence + the 25 m drift rule (B4) ----
    val t1 = tileA[0]
    MapLayers.setMuted("flockoff", "cameras", "t1", true, t1.lat, t1.lon)
    check(MapLayers.mutes("flockoff", "cameras").containsKey("t1"),
        "mute persists in the host store")
    check(MapLayers.isMuted("flockoff", "cameras", "t1", t1.lat, t1.lon),
        "mute holds at the pinned position")
    check(MapLayers.isMuted("flockoff", "cameras", "t1",
        t1.lat + 0.0001, t1.lon), "mute follows a <=25 m move")
    check(!MapLayers.isMuted("flockoff", "cameras", "t1",
        t1.lat + 0.01, t1.lon), "mute lapses beyond 25 m (B4)")
    check(!MapLayers.mutes("flockoff", "cameras").containsKey("t1"),
        "lapsed mute is dropped from the store")

    // ---- marks (§13.3/D9) ----
    val mk = MapLayers.addMark("flockoff", def, t1.lat, t1.lon, "seen it")
    check(mk != null && mk.pointId == "t1",
        "mark at a camera binds to its point id")
    check(MapLayers.addMark("flockoff", def,
        t1.lat + 0.02, t1.lon, "") == null,
        "mark with no camera within 25 m is refused")
    check(MapLayers.marks("flockoff", "cameras").size == 1,
        "mark persists")
    check(MapLayers.log("flockoff").any { it.text.contains("Marked") },
        "mark event lands in the app log")

    // ---- marker computation (§5.3) ----
    val region = doubleArrayOf(41.75, -73.95, 41.25, -73.75)
    val overview = MapLayers.computeMarkers(def, 8, region,
        { la, lo -> Pair(((lo + 73.85) * 1000).toFloat(),
            ((41.72 - la) * 1000).toFloat()) }, 41.72, -73.85)
    check(overview.count { !it.mark } == 2,
        "zoom 8: overview renders one marker per cell (2)")
    check(overview.any { it.cluster == 6 },
        "zoom 8: the 6-camera cell carries its count")
    // Projection chosen so the six tile-83 cameras share one 96px
    // cell (x 10..16, y 20..50) and t7 lands several cells away
    // (y 450).
    val clustered = MapLayers.computeMarkers(def, 11, region,
        { la, lo -> Pair(((lo + 74.0) * 100).toFloat(),
            ((41.75 - la) * 1000).toFloat()) }, 41.72, -73.85)
    val singles = clustered.filter { it.pointId != null && !it.mark }
    val clusters = clustered.filter { it.cluster > 1 }
    check(clusters.size == 1 && clusters[0].cluster == 6,
        "zoom 11: >3 in a 96px cell collapses to a cluster of 6")
    check(singles.size == 1 && singles[0].pointId == "t7",
        "zoom 11: the isolated camera stays a single marker")
    val street = MapLayers.computeMarkers(def, 14, region,
        { la, lo -> Pair(((lo + 73.85) * 10000).toFloat(),
            ((41.72 - la) * 10000).toFloat()) }, 41.72, -73.85)
    check(street.count { it.pointId != null && !it.mark } == 7,
        "zoom 14: all 7 cameras are individual markers")
    check(street.any { it.mark && it.pointId == "t1" },
        "the user's mark renders with the hollow variant flag")

    // ---- pack containment (default offer input, §3.3) ----
    check(MapLayers.packContains(pack, 41.72, -73.85),
        "pack overview contains the test fix")
    check(!MapLayers.packContains(pack, 34.0, -118.0),
        "pack overview excludes a far-away fix")

    // ---- uninstall state removal (B5) ----
    MapLayers.setMuted("flockoff", "cameras", "t2", true)
    MapLayers.forgetApp("flockoff")
    check(MapLayers.mutes("flockoff", "cameras").isEmpty() &&
        MapLayers.marks("flockoff", "cameras").isEmpty(),
        "forgetApp clears mutes + marks")
    check(!MapLayers.isVisible("flockoff", "cameras"),
        "forgetApp clears the layer toggle")
    check(MapLayers.installedPacks("flockoff").size == 1,
        "forgetApp leaves packs on disk (deletion is offered, B5)")
    MapLayers.deletePack("flockoff", "alpr-test")
    check(MapLayers.installedPacks("flockoff").isEmpty(),
        "deletePack removes the pack")

    println("----")
    println("$checks checks, $failures failures")
    exitProcess(if (failures == 0) 0 else 1)
}
