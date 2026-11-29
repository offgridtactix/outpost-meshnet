package com.offgridtactix.outpost

import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.io.InputStream
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest
import java.util.concurrent.Executors
import java.util.zip.GZIPInputStream
import java.util.zip.ZipInputStream
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.floor
import kotlin.math.sin
import kotlin.math.sqrt

/**
 * Expansion map layers + datapacks (0.9.52, Sandbox API 2 v1a —
 * ALPR-ALERTS-SPEC §3/§4/§5). The host side of the `map` Lua
 * namespace: layer definitions come from installed apps' manifests
 * (§4.3 map_layers blocks, mirrored into [LayerDef] by the store),
 * and this object owns everything the spec assigns to the host —
 * layer visibility state (uiPrefs, keyed per <appId>:<layerId>),
 * datapack download/verify/storage (§3.3), viewport tile loading
 * and overview clustering (§5.3), and the per-app mute / mark /
 * event-log stores (§5.4, §6.3, §10, §13.3 — "writes go through
 * this same store via the host", so the pinned record survives
 * dataset updates).
 *
 * Privacy (§12) is structural here: the dataset is fully offline
 * after a user-asked download; nothing in this file transmits
 * location, mutes, marks, or log lines anywhere. Marks leave the
 * device only as a user-tapped share-sheet export assembled by
 * the app itself.
 *
 * The pure pieces (catalog datapack parsing, sha256, grid math,
 * clustering, pack containment) avoid Android APIs so the JVM
 * harness in android/maplayer-test can exercise them; [init]
 * binds the Android roots and [initForTest] binds bare files.
 */
object MapLayers {

    // ---------------- data model ----------------

    /** One manifest map_layers entry (§4.3), host-mirrored. */
    data class LayerDef(
        val appId: String, val appName: String, val layerId: String,
        val title: String, val glyph: String,
        /** Datapack family ("alpr") or null for an inline layer. */
        val family: String?,
        val callout: List<String>, val actions: List<String>) {
        val key: String get() = "$appId:$layerId"
    }

    /** A single mapped point (datapack record §3.2 or inline
     *  map.set_points entry). lat/lon are degrees. */
    data class PackPoint(val id: String, val lat: Double, val lon: Double,
                         val kind: String = "", val source: String = "",
                         val date: String = "")

    /** A user mark (§13.3/D9): bound to a mapped point's id, drawn
     *  with the hollow badge variant, device-only. */
    data class Mark(val id: String, val pointId: String, val lat: Double,
                    val lon: Double, val note: String, val createdAt: Long)

    data class LogLine(val t: Long, val text: String)

    /** A catalog datapacks entry (§3.3). */
    data class DatapackEntry(val id: String, val name: String,
                             val version: String, val pkg: String,
                             val size: Long, val sha256: String,
                             val cameras: Int, val license: String,
                             val attribution: String, val updated: String)

    /** One family pack as the app / pack manager sees it: the
     *  catalog entry merged with the on-disk state (§3.3). */
    data class PackState(val entry: DatapackEntry?,
                         val installed: InstalledPack?) {
        val id: String get() = entry?.id ?: installed!!.packId
        val name: String get() = entry?.name ?: installed!!.name
        val version: String get() = entry?.version ?: installed!!.version
        val update: Boolean get() = entry != null && installed != null &&
            entry.version != installed.version
    }

    /** A downloaded pack on disk: extracted dir + installed.json.
     *  [source] is pack.json's source line (the per-point records
     *  carry kind/date only — §3.2). */
    data class InstalledPack(val appId: String, val packId: String,
                             val name: String, val version: String,
                             val cameras: Int, val downloadedAt: Long,
                             val dir: File, val overview: List<OvCell>,
                             val source: String = "")

    data class OvCell(val gx: Int, val gy: Int, val count: Int,
                      val lat: Double, val lon: Double)

    /** One drawable marker for MapView, computed per frame state. */
    data class VisiblePoint(val lat: Double, val lon: Double,
                            val glyph: String, val muted: Boolean,
                            val mark: Boolean, val cluster: Int,
                            val layerKey: String, val pointId: String?)

    /** Boolean key-value backing for layer visibility (uiPrefs on
     *  device; in-memory in the harness). */
    interface BoolStore {
        fun get(key: String, def: Boolean): Boolean
        fun put(key: String, on: Boolean)
        fun remove(key: String)
    }

    // ---------------- state ----------------

    private var root: File? = null            // filesDir/expansions
    private var bools: BoolStore? = null
    @Volatile private var defs: List<LayerDef> = emptyList()
    private val inline = HashMap<String, List<PackPoint>>()
    private val io = Executors.newSingleThreadExecutor { r ->
        Thread(r, "maplayers-io").apply { isDaemon = true } }
    private val tileCache = HashMap<String, List<PackPoint>>()
    private val tileLoading = HashSet<String>()
    private val overviewCache = HashMap<String, List<OvCell>>()
    /** Host log sink (the app's Radio Log); set by MainActivity. */
    var hostLog: (String) -> Unit = {}

    fun init(ctx: android.content.Context) {
        val app = ctx.applicationContext
        root = File(app.filesDir, "expansions")
        val prefs = app.getSharedPreferences("overland_ui",
            android.content.Context.MODE_PRIVATE)
        bools = object : BoolStore {
            override fun get(key: String, def: Boolean) =
                prefs.getBoolean(key, def)
            override fun put(key: String, on: Boolean) {
                prefs.edit().putBoolean(key, on).apply() }
            override fun remove(key: String) {
                prefs.edit().remove(key).apply() }
        }
    }

    /** Harness binding: bare-file roots, in-memory booleans. */
    fun initForTest(rootDir: File) {
        root = rootDir
        val mem = HashMap<String, Boolean>()
        bools = object : BoolStore {
            override fun get(key: String, def: Boolean) = mem[key] ?: def
            override fun put(key: String, on: Boolean) { mem[key] = on }
            override fun remove(key: String) { mem.remove(key) }
        }
    }

    private fun rootOrNull(): File? = root?.apply { mkdirs() }

    // ---------------- layer definitions / visibility ----------------

    /** Rebuild the layer registry from installed apps' manifests.
     *  Called by the host whenever the installed set changes. */
    fun sync(newDefs: List<LayerDef>) {
        defs = newDefs
        val keys = newDefs.map { it.key }.toSet()
        inline.keys.retainAll(keys)
    }

    fun layers(): List<LayerDef> = defs
    fun layer(appId: String, layerId: String): LayerDef? =
        defs.firstOrNull { it.appId == appId && it.layerId == layerId }
    fun layerByKey(key: String): LayerDef? = defs.firstOrNull { it.key == key }

    private fun visKey(appId: String, layerId: String) =
        "explayer_$appId:$layerId"

    /** Layer visibility (§5.1): default OFF for datapack layers —
     *  and for every layer in v1a; the user opts in per layer. */
    fun isVisible(appId: String, layerId: String): Boolean =
        bools?.get(visKey(appId, layerId), false) ?: false

    fun setVisible(appId: String, layerId: String, on: Boolean) {
        bools?.put(visKey(appId, layerId), on)
    }

    // ---------------- inline points (§4.2) ----------------

    const val INLINE_CAP = 2000

    /** Returns null on success, else the spec's error string:
     *  "cap" over 2,000 points, "datapack" on a datapack layer,
     *  "layer" for an unknown layer. */
    fun setPoints(appId: String, layerId: String,
                  points: List<PackPoint>): String? {
        val def = layer(appId, layerId) ?: return "layer"
        if (def.family != null) return "datapack"
        if (points.size > INLINE_CAP) return "cap"
        inline[def.key] = points
        return null
    }

    fun inlinePoints(key: String): List<PackPoint> = inline[key] ?: emptyList()

    /** Total points currently behind a layer (nil in Lua when the
     *  count is not knowable without loading the national set —
     *  datapack layers report the downloaded packs' camera total). */
    fun pointCount(appId: String, layerId: String): Int? {
        val def = layer(appId, layerId) ?: return null
        if (def.family == null) return inline[def.key]?.size ?: 0
        val packs = installedPacks(appId).filter {
            familyMember(def.family, it.packId) }
        if (packs.isEmpty()) return null
        return packs.sumOf { it.cameras }
    }

    // ---------------- per-app state store (mutes / marks / log) ----

    private fun stateFile(appId: String): File? =
        rootOrNull()?.let { File(File(it, "mapstate").apply { mkdirs() },
            "$appId.json") }

    private fun readState(appId: String): JSONObject {
        val f = stateFile(appId) ?: return JSONObject()
        if (!f.exists()) return JSONObject()
        return try { JSONObject(f.readText()) } catch (e: Exception) {
            JSONObject() }
    }

    private fun writeState(appId: String, st: JSONObject) {
        val f = stateFile(appId) ?: return
        try { f.writeText(st.toString()) } catch (e: Exception) {}
    }

    private fun layerState(st: JSONObject, layerId: String): JSONObject {
        val layers = st.optJSONObject("layers") ?: JSONObject()
            .also { st.put("layers", it) }
        return layers.optJSONObject(layerId) ?: JSONObject()
            .also { layers.put(layerId, it) }
    }

    /** Muted point ids for a layer, with their last-known coords
     *  (the §B4 drift rule needs the pinned position). */
    fun mutes(appId: String, layerId: String): Map<String, Pair<Double, Double>> {
        val m = layerState(readState(appId), layerId).optJSONObject("mutes")
            ?: return emptyMap()
        val out = LinkedHashMap<String, Pair<Double, Double>>()
        val keys = m.keys()
        while (keys.hasNext()) {
            val k = keys.next()
            val o = m.optJSONObject(k) ?: continue
            out[k] = o.optDouble("a", 0.0) / 1e6 to o.optDouble("o", 0.0) / 1e6
        }
        return out
    }

    fun setMuted(appId: String, layerId: String, pointId: String,
                 on: Boolean, lat: Double? = null, lon: Double? = null) {
        val st = readState(appId)
        val ls = layerState(st, layerId)
        val m = ls.optJSONObject("mutes") ?: JSONObject()
            .also { ls.put("mutes", it) }
        if (on) {
            val o = JSONObject()
            if (lat != null && lon != null) {
                o.put("a", (lat * 1e6).toInt()); o.put("o", (lon * 1e6).toInt())
            }
            m.put(pointId, o)
            appendLogLocked(st, "Muted camera $pointId")
        } else {
            m.remove(pointId)
            appendLogLocked(st, "Unmuted camera $pointId")
        }
        writeState(appId, st)
    }

    fun isMuted(appId: String, layerId: String, pointId: String,
                lat: Double, lon: Double): Boolean {
        val mm = mutes(appId, layerId)
        val pin = mm[pointId] ?: return false
        // §B4 drift rule: the mute follows the camera while it stays
        // within 25 m of the pinned position; beyond that it lapses.
        if (pin.first == 0.0 && pin.second == 0.0) return true
        val d = distMeters(pin.first, pin.second, lat, lon)
        if (d > 25.0) {
            setMuted(appId, layerId, pointId, false)
            return false
        }
        if (d > 0.5) setMuted(appId, layerId, pointId, true, lat, lon)
        return true
    }

    fun marks(appId: String, layerId: String): List<Mark> {
        val arr = layerState(readState(appId), layerId).optJSONArray("marks")
            ?: return emptyList()
        val out = ArrayList<Mark>()
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            out.add(Mark(o.optString("id"), o.optString("point"),
                o.optDouble("a", 0.0) / 1e6, o.optDouble("o", 0.0) / 1e6,
                o.optString("note"), o.optLong("t")))
        }
        return out
    }

    /** File a mark (§13.3/D9): binds to the nearest mapped point
     *  within 25 m of the fix; returns the mark, or null when no
     *  mapped camera is that close. */
    fun addMark(appId: String, def: LayerDef, lat: Double, lon: Double,
                note: String): Mark? {
        val near = nearestPoint(def, lat, lon, 25.0) ?: return null
        val st = readState(appId)
        val ls = layerState(st, def.layerId)
        val arr = ls.optJSONArray("marks") ?: JSONArray()
            .also { ls.put("marks", it) }
        val now = System.currentTimeMillis()
        val mark = Mark("m" + now.toString(36) + (arr.length() % 97),
            near.id, near.lat, near.lon, note, now)
        val o = JSONObject()
        o.put("id", mark.id); o.put("point", mark.pointId)
        o.put("a", (mark.lat * 1e6).toInt()); o.put("o", (mark.lon * 1e6).toInt())
        o.put("note", mark.note); o.put("t", mark.createdAt)
        arr.put(o)
        appendLogLocked(st, "Marked camera ${near.id}")
        writeState(appId, st)
        return mark
    }

    fun delMark(appId: String, layerId: String, markId: String): Boolean {
        val st = readState(appId)
        val ls = layerState(st, layerId)
        val arr = ls.optJSONArray("marks") ?: return false
        val keep = JSONArray()
        var hit = false
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            if (o.optString("id") == markId) hit = true else keep.put(o)
        }
        if (!hit) return false
        ls.put("marks", keep)
        appendLogLocked(st, "Deleted a mark")
        writeState(appId, st)
        return true
    }

    private fun appendLogLocked(st: JSONObject, text: String) {
        val arr = st.optJSONArray("log") ?: JSONArray()
            .also { st.put("log", it) }
        val o = JSONObject()
        o.put("t", System.currentTimeMillis()); o.put("text", text)
        arr.put(o)
        while (arr.length() > 200) arr.remove(0)
    }

    fun log(appId: String): List<LogLine> {
        val arr = readState(appId).optJSONArray("log") ?: return emptyList()
        val out = ArrayList<LogLine>()
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            out.add(LogLine(o.optLong("t"), o.optString("text")))
        }
        return out
    }

    /** Append one line to an app's event log from outside the mute /
     *  mark paths (0.9.58: proximity alerts, ALPR spec §10 — the log
     *  screen lists alerts beside mute/mark events). Same 200-line
     *  ring as every other entry. */
    fun appendLog(appId: String, text: String) {
        val st = readState(appId)
        appendLogLocked(st, text)
        writeState(appId, st)
    }

    /** Uninstall (§5.3/B5): layer defs drop via [sync]; the mute /
     *  mark / log state and the visibility toggles go here.
     *  Downloaded packs are NOT deleted — the store offers their
     *  deletion separately ([packsForApp] / [deletePack]). */
    fun forgetApp(appId: String) {
        stateFile(appId)?.delete()
        defs.filter { it.appId == appId }.forEach {
            bools?.remove(visKey(it.appId, it.layerId)) }
        inline.keys.removeAll(
            defs.filter { it.appId == appId }.map { it.key }.toSet())
    }

    // ---------------- datapacks (§3.2 / §3.3) ----------------

    /** Family membership: a pack belongs to family F when its id
     *  is F or F + "-…" (alpr → alpr-us-ny, alpr-us-ca). */
    fun familyMember(family: String, packId: String): Boolean =
        packId == family || packId.startsWith("$family-")

    /** Parse the catalog's top-level datapacks section (§3.3). */
    fun parseDatapacks(catalog: JSONObject): List<DatapackEntry> {
        val arr = catalog.optJSONArray("datapacks") ?: return emptyList()
        val out = ArrayList<DatapackEntry>()
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val id = o.optString("id")
            val pkg = o.optString("package")
            if (id.isBlank() || pkg.isBlank()) continue
            out.add(DatapackEntry(id, o.optString("name", id),
                o.optString("version"), pkg, o.optLong("size"),
                o.optString("sha256"), o.optInt("cameras"),
                o.optString("license"), o.optString("attribution"),
                o.optString("updated")))
        }
        return out
    }

    fun sha256Hex(bytes: ByteArray): String {
        val d = MessageDigest.getInstance("SHA-256").digest(bytes)
        val sb = StringBuilder(d.size * 2)
        for (b in d) sb.append("%02x".format(b.toInt() and 0xff))
        return sb.toString()
    }

    private fun packsRoot(): File? =
        rootOrNull()?.let { File(it, "packs").apply { mkdirs() } }

    fun packDir(appId: String, packId: String): File? =
        packsRoot()?.let { File(File(it, appId), packId) }

    fun installedPacks(appId: String): List<InstalledPack> {
        val base = packsRoot()?.let { File(it, appId) } ?: return emptyList()
        if (!base.isDirectory) return emptyList()
        val out = ArrayList<InstalledPack>()
        for (d in base.listFiles() ?: emptyArray()) {
            if (!d.isDirectory) continue
            val meta = File(d, "installed.json")
            if (!meta.exists()) continue
            try {
                val o = JSONObject(meta.readText())
                val src = try {
                    JSONObject(File(d, "pack.json").readText())
                        .optString("source")
                } catch (e: Exception) { "" }
                out.add(InstalledPack(appId, o.optString("id", d.name),
                    o.optString("name", d.name), o.optString("version"),
                    o.optInt("cameras"), o.optLong("downloadedAt"), d,
                    overview(d), src))
            } catch (e: Exception) { /* half-written pack: invisible */ }
        }
        return out.sortedBy { it.name }
    }

    fun packsForApp(appId: String): List<InstalledPack> = installedPacks(appId)

    /** The source line shared by a family's downloaded packs
     *  (callout "Source" field — per-point records carry none). */
    fun familySource(appId: String, family: String): String? =
        installedPacks(appId).firstOrNull {
            familyMember(family, it.packId) && it.source.isNotBlank()
        }?.source

    fun deletePack(appId: String, packId: String) {
        packDir(appId, packId)?.deleteRecursively()
        overviewCache.keys.removeAll { it.startsWith("$packId@") }
        tileCache.keys.removeAll { it.startsWith("$packId:") }
    }

    fun overview(packDir: File): List<OvCell> {
        val f = File(packDir, "overview.json")
        val key = "${packDir.name}@${f.lastModified()}"
        overviewCache[key]?.let { return it }
        val out = ArrayList<OvCell>()
        if (f.exists()) {
            try {
                val arr = JSONArray(f.readText())
                for (i in 0 until arr.length()) {
                    val o = arr.optJSONObject(i) ?: continue
                    val g = o.optJSONArray("g") ?: continue
                    out.add(OvCell(g.optInt(0), g.optInt(1),
                        o.optInt("c"), o.optDouble("a", 0.0) / 1e6,
                        o.optDouble("o", 0.0) / 1e6))
                }
            } catch (e: Exception) { hostLog("ALPR overview unreadable: $e") }
        }
        overviewCache[key] = out
        return out
    }

    /** Default offer (§3.3): the downloaded-or-catalog pack whose
     *  overview cells surround the fix — chosen on-device from the
     *  pack's own overview, never uploaded. */
    fun packContains(pack: InstalledPack, lat: Double, lon: Double): Boolean {
        val gx = floor(lon * 2).toInt(); val gy = floor(lat * 2).toInt()
        return pack.overview.any { abs(it.gx - gx) <= 1 && abs(it.gy - gy) <= 1 }
    }

    /** Transport seam for [downloadPack] (the JVM harness swaps in
     *  a file stream — sandboxed test rigs have no raw TCP). */
    internal var urlStream: (String) -> InputStream = { url ->
        val conn = URL(url).openConnection() as HttpURLConnection
        conn.connectTimeout = 15000; conn.readTimeout = 60000
        conn.setRequestProperty("User-Agent", "Outpost")
        conn.instanceFollowRedirects = true
        conn.inputStream
    }

    /** Download → sha256 verify → extract (§3.3): the checksum is
     *  verified BEFORE extraction; a mismatch refuses the pack
     *  whole (§17 B4). Runs on the io thread; [cb] fires there. */
    fun downloadPack(appId: String, entry: DatapackEntry, url: String,
                     cb: (Boolean, String?) -> Unit) {
        io.execute {
            var tmpZip: File? = null
            var tmpDir: File? = null
            try {
                val base = packsRoot() ?: throw java.io.IOException("no storage")
                val appDir = File(base, appId).apply { mkdirs() }
                tmpZip = File(appDir, ".dl-${entry.id}.zip")
                val digest = MessageDigest.getInstance("SHA-256")
                urlStream(url).use { ins ->
                    FileOutputStream(tmpZip).use { out ->
                        val buf = ByteArray(64 * 1024)
                        while (true) {
                            val n = ins.read(buf)
                            if (n < 0) break
                            digest.update(buf, 0, n); out.write(buf, 0, n)
                        }
                    }
                }
                val got = digest.digest().joinToString("") {
                    "%02x".format(it.toInt() and 0xff) }
                if (!got.equals(entry.sha256, ignoreCase = true)) {
                    tmpZip.delete()
                    cb(false, "checksum"); return@execute
                }
                if (entry.size > 0 && tmpZip.length() != entry.size) {
                    tmpZip.delete()
                    cb(false, "size"); return@execute
                }
                // Verified — only now extract.
                tmpDir = File(appDir, ".ex-${entry.id}")
                val exDir = tmpDir!!
                exDir.deleteRecursively(); exDir.mkdirs()
                ZipInputStream(tmpZip.inputStream()).use { zin ->
                    var e = zin.nextEntry
                    while (e != null) {
                        val out = File(exDir, e.name)
                        if (!out.canonicalPath.startsWith(
                                exDir.canonicalPath)) {
                            throw java.io.IOException("bad entry") }
                        if (e.isDirectory) out.mkdirs() else {
                            out.parentFile?.mkdirs()
                            out.outputStream().use { zin.copyTo(it) }
                        }
                        zin.closeEntry(); e = zin.nextEntry
                    }
                }
                val metaFile = File(exDir, "pack.json")
                if (!metaFile.exists())
                    throw java.io.IOException("no pack.json")
                val meta = JSONObject(metaFile.readText())
                if (meta.optString("id") != entry.id)
                    throw java.io.IOException("pack id mismatch")
                val side = JSONObject()
                side.put("id", entry.id); side.put("name", entry.name)
                side.put("version", entry.version)
                side.put("cameras", meta.optInt("cameras", entry.cameras))
                side.put("downloadedAt", System.currentTimeMillis())
                File(exDir, "installed.json").writeText(side.toString())
                val dest = File(appDir, entry.id)
                dest.deleteRecursively()
                if (!exDir.renameTo(dest))
                    throw java.io.IOException("install move failed")
                tmpDir = null
                overviewCache.keys.removeAll { it.startsWith("${entry.id}@") }
                tileCache.keys.removeAll { it.startsWith("${entry.id}:") }
                cb(true, null)
            } catch (e: Exception) {
                tmpDir?.deleteRecursively()
                cb(false, e.message ?: "download failed")
            } finally {
                tmpZip?.delete()
            }
        }
    }

    // ---------------- tiles (§3.2 / §5.3) ----------------

    /** The 0.5° grid cell holding a position: gx = floor(lon*2),
     *  gy = floor(lat*2) (pack.json's declared grid). */
    fun cellOf(lat: Double, lon: Double): Pair<Int, Int> =
        floor(lon * 2).toInt() to floor(lat * 2).toInt()

    fun tileFileName(gx: Int, gy: Int) = "${gx}_${gy}.json.gz"

    /** Parse one gzipped tile. A corrupt tile yields an empty list
     *  and a log line (§3.2: that cell renders empty; the damage
     *  is logged, never fatal). */
    fun parseTile(stream: InputStream, gx: Int, gy: Int): List<PackPoint> {
        return try {
            val text = GZIPInputStream(stream).readBytes()
                .toString(Charsets.UTF_8)
            val arr = JSONArray(text)
            val out = ArrayList<PackPoint>(arr.length())
            for (i in 0 until arr.length()) {
                val o = arr.optJSONObject(i) ?: continue
                out.add(PackPoint(o.optString("i"),
                    o.optDouble("a", 0.0) / 1e6, o.optDouble("o", 0.0) / 1e6,
                    o.optString("k"), "", o.optString("s")))
            }
            out
        } catch (e: Exception) {
            hostLog("Camera data tile ${gx}_${gy} is damaged and was " +
                "skipped — that cell shows no cameras.")
            emptyList()
        }
    }

    fun loadTile(pack: InstalledPack, gx: Int, gy: Int): List<PackPoint> {
        val key = "${pack.packId}:$gx,$gy"
        tileCache[key]?.let { return it }
        val f = File(File(pack.dir, "tiles"), tileFileName(gx, gy))
        val pts = if (f.exists()) f.inputStream().use {
            parseTile(it, gx, gy) } else emptyList()
        tileCache[key] = pts
        return pts
    }

    /** Async-ensure the tiles intersecting [region] (+1 cell of
     *  margin, §5.3); [cb] fires on the io thread when any new tile
     *  landed in the cache. */
    fun ensureTiles(packs: List<InstalledPack>, region: DoubleArray,
                    cb: () -> Unit) {
        val (n, w, s, e) = listOf(region[0], region[1], region[2], region[3])
        val cells = ArrayList<Pair<Int, Int>>()
        val (gx0, gy1) = cellOf(n, w); val (gx1, gy0) = cellOf(s, e)
        for (gx in (gx0 - 1)..(gx1 + 1)) for (gy in (gy0 - 1)..(gy1 + 1))
            cells.add(gx to gy)
        val missing = ArrayList<Triple<InstalledPack, Int, Int>>()
        synchronized(tileLoading) {
            for (p in packs) for ((gx, gy) in cells) {
                val key = "${p.packId}:$gx,$gy"
                if (key !in tileCache && tileLoading.add(key))
                    missing.add(Triple(p, gx, gy))
            }
        }
        if (missing.isEmpty()) return
        io.execute {
            for ((p, gx, gy) in missing) {
                loadTile(p, gx, gy)
                synchronized(tileLoading) {
                    tileLoading.remove("${p.packId}:$gx,$gy") }
            }
            cb()
        }
    }

    /** Points from loaded tiles inside [region] (no I/O — tiles
     *  arrive via [ensureTiles]). */
    fun tilePoints(packs: List<InstalledPack>,
                   region: DoubleArray): List<PackPoint> {
        val out = ArrayList<PackPoint>()
        val (gx0, gy1) = cellOf(region[0], region[1])
        val (gx1, gy0) = cellOf(region[2], region[3])
        for (p in packs) for (gx in gx0..gx1) for (gy in gy0..gy1) {
            val pts = tileCache["${p.packId}:$gx,$gy"] ?: continue
            for (pt in pts) if (pt.lat in region[2]..region[0] &&
                pt.lon in region[1]..region[3]) out.add(pt)
        }
        return out
    }

    /** The nearest mapped point to a fix across a layer's data —
     *  inline points and the fix's own tile neighborhood (§13.3). */
    fun nearestPoint(def: LayerDef, lat: Double, lon: Double,
                     maxM: Double): PackPoint? {
        var best: PackPoint? = null; var bestD = maxM
        fun consider(pt: PackPoint) {
            val d = distMeters(lat, lon, pt.lat, pt.lon)
            if (d <= bestD) { bestD = d; best = pt }
        }
        inlinePoints(def.key).forEach(::consider)
        if (def.family != null) {
            val packs = installedPacks(def.appId).filter {
                familyMember(def.family, it.packId) }
            val (cgx, cgy) = cellOf(lat, lon)
            for (p in packs) for (gx in (cgx - 1)..(cgx + 1))
                for (gy in (cgy - 1)..(cgy + 1))
                    loadTile(p, gx, gy).forEach(::consider)
        }
        return best
    }

    fun pointById(def: LayerDef, pointId: String): PackPoint? {
        inlinePoints(def.key).firstOrNull { it.id == pointId }
            ?.let { return it }
        if (def.family != null) {
            val packs = installedPacks(def.appId).filter {
                familyMember(def.family, it.packId) }
            for (p in packs) {
                // The fix's neighborhood is unknown for a bare id —
                // search loaded tiles only (callouts originate from
                // rendered markers, whose tiles are loaded).
                for ((k, pts) in tileCache) {
                    if (!k.startsWith("${p.packId}:")) continue
                    pts.firstOrNull { it.id == pointId }?.let { return it }
                }
            }
        }
        return null
    }

    // ---------------- marker computation (§5.3) ----------------

    /**
     * Compute one layer's drawable markers for a frame.
     * [region] = [N, W, S, E]; [project] maps lat/lon to view px
     * (for the 96 px clustering grid); zooms 3–10 draw overview
     * clusters (a count-1 cell renders as a plain marker from
     * zoom 9), 11–12 cluster tile points on the grid (>3 in a
     * cell collapses), 13–18 draw individuals. The 500-marker
     * frame cap keeps the nearest to the viewport center.
     */
    fun computeMarkers(def: LayerDef, zoom: Int, region: DoubleArray,
                       project: (Double, Double) -> Pair<Float, Float>?,
                       centerLat: Double, centerLon: Double):
        List<VisiblePoint> {
        val out = ArrayList<VisiblePoint>()
        val packs = if (def.family != null)
            installedPacks(def.appId).filter {
                familyMember(def.family, it.packId) } else emptyList()
        val mutes = mutes(def.appId, def.layerId)
        fun muted(pt: PackPoint): Boolean {
            val pin = mutes[pt.id] ?: return false
            if (pin.first == 0.0 && pin.second == 0.0) return true
            val d = distMeters(pin.first, pin.second, pt.lat, pt.lon)
            return d <= 25.0
        }
        if (zoom <= 10) {
            for (p in packs) for (c in p.overview) {
                if (c.lat !in region[2]..region[0] ||
                    c.lon !in region[1]..region[3]) continue
                if (c.count == 1 && zoom >= 9)
                    out.add(VisiblePoint(c.lat, c.lon, def.glyph, false,
                        false, 1, def.key, null))
                else
                    out.add(VisiblePoint(c.lat, c.lon, def.glyph, false,
                        false, c.count, def.key, null))
            }
            // Inline layers have no overview: draw their points.
            if (def.family == null) for (pt in inlinePoints(def.key)) {
                if (pt.lat in region[2]..region[0] &&
                    pt.lon in region[1]..region[3])
                    out.add(VisiblePoint(pt.lat, pt.lon, def.glyph,
                        muted(pt), false, 0, def.key, pt.id))
            }
        } else {
            val pts = ArrayList<PackPoint>()
            pts.addAll(tilePoints(packs, region))
            if (def.family == null) pts.addAll(
                inlinePoints(def.key).filter {
                    it.lat in region[2]..region[0] &&
                        it.lon in region[1]..region[3] })
            if (zoom <= 12) {
                val cells = HashMap<Pair<Int, Int>, ArrayList<PackPoint>>()
                for (pt in pts) {
                    val px = project(pt.lat, pt.lon) ?: continue
                    val cell = floor(px.first / 96f).toInt() to
                        floor(px.second / 96f).toInt()
                    cells.getOrPut(cell) { ArrayList() }.add(pt)
                }
                for ((_, cellPts) in cells) {
                    if (cellPts.size <= 3) {
                        for (pt in cellPts) out.add(VisiblePoint(pt.lat,
                            pt.lon, def.glyph, muted(pt), false, 0,
                            def.key, pt.id))
                    } else {
                        val la = cellPts.sumOf { it.lat } / cellPts.size
                        val lo = cellPts.sumOf { it.lon } / cellPts.size
                        out.add(VisiblePoint(la, lo, def.glyph, false,
                            false, cellPts.size, def.key, null))
                    }
                }
            } else {
                for (pt in pts) out.add(VisiblePoint(pt.lat, pt.lon,
                    def.glyph, muted(pt), false, 0, def.key, pt.id))
            }
        }
        // Marks ride every zoom — they are the user's own data.
        for (mk in marks(def.appId, def.layerId)) {
            if (mk.lat in region[2]..region[0] &&
                mk.lon in region[1]..region[3])
                out.add(VisiblePoint(mk.lat, mk.lon, def.glyph, false,
                    true, 0, def.key, mk.pointId))
        }
        if (out.size > 500) {
            out.sortBy { distMeters(centerLat, centerLon, it.lat, it.lon) }
            return out.take(500)
        }
        return out
    }

    // ---------------- geo math ----------------

    fun distMeters(la1: Double, lo1: Double, la2: Double, lo2: Double): Double {
        val r = 6371000.0
        val p1 = Math.toRadians(la1); val p2 = Math.toRadians(la2)
        val dp = Math.toRadians(la2 - la1); val dl = Math.toRadians(lo2 - lo1)
        val a = sin(dp / 2) * sin(dp / 2) +
            cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2)
        return 2 * r * kotlin.math.atan2(sqrt(a), sqrt(1 - a))
    }

    /** Initial bearing la1/lo1 → la2/lo2, degrees 0–360. */
    fun bearingDeg(la1: Double, lo1: Double, la2: Double, lo2: Double): Double {
        val y = sin(Math.toRadians(lo2 - lo1)) * cos(Math.toRadians(la2))
        val x = cos(Math.toRadians(la1)) * sin(Math.toRadians(la2)) -
            sin(Math.toRadians(la1)) * cos(Math.toRadians(la2)) *
            cos(Math.toRadians(lo2 - lo1))
        return (Math.toDegrees(kotlin.math.atan2(y, x)) + 360.0) % 360.0
    }
}
